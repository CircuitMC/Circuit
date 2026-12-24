// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "command_echo.hpp"
#include "command_feedback.hpp"
#include "data_command.hpp"
#include "inventory_line.hpp"
#include "operation_feedback.hpp"
#include "../server/server_data.hpp"
#include <algorithm>
#include <stdexcept>

namespace circuit::view {
using namespace contracts;

void Sessions::placement_commit(const runtime::PlacementUpdate& update, net::Outbox& outbox) {
    using enum gameplay::PlacementStatus;
    using namespace command_feedback;
    const auto& result = update.result;
    const auto& command = update.command;
    const auto owned = !placement_requests_.empty() && placement_requests_.front().admission == update.admission;
    const auto send = [&](const net::Bytes& packet) { broadcast(packet, outbox); };
    std::size_t writes{};
    for (const auto& store : command.stores) {
        if (std::holds_alternative<StoreBlock>(store.target)) continue;
        if (const auto* path = std::get_if<StorePath>(&store.target)) {
            if (owned) --placement_storage_;
            if (!result.assigned()) continue;
            const auto& write = result.storage.at(writes++);
            if (write && !storage_.apply({path->id, write->saved}, write->live))
                throw std::logic_error("placement storage projection diverged");
        } else {
            if (owned) --placement_scores_;
            if (!result.assigned() || !store.active(result.gate())) continue;
            const auto value = store.value(result.value(false), result.value(true) != 0);
            for (const auto& key : std::get<std::vector<ScoreKey>>(store.target)) {
                const ScoreMutation score{ScoreMutation::Set{key, value}};
                scores_->commit({update.admission, score, value}, send);
            }
        }
    }
    if (!owned) return;
    auto request = std::move(placement_requests_.front());
    placement_requests_.pop_front();
    // The chat tells of a death before the command that caused it reports.
    const auto user = [](const BoundActor& actor) { return !actor.id.value; };
    const auto* harm = command.operation ? std::get_if<DamageAction>(&*command.operation) : nullptr;
    const bool deadly = harm ? user(harm->target) || harm->direct : !command.effect && std::ranges::any_of(command.actors, user);
    if (deadly || !late_replies_.empty())
        late_replies_.push_back({std::move(request), command, result});
    else placement_reply(request, command, result, outbox);
}

// The entity can be gone after its first turn, so its birth names it.
std::optional<protocol::nbt::Tag> Sessions::summon_line(const runtime::Engine& engine, std::uint64_t admission) const {
    const auto& events = engine.events();
    const auto found = std::ranges::find_if(events, [&](const auto& e) { return e.kind == TraceKind::command_applied && e.a == admission; });
    if (found == events.end() || std::next(found) == events.end() || std::next(found)->kind != TraceKind::entity_spawned) return {};
    const auto& birth = *std::next(found);
    const auto body = engine.appearance(birth.dimension, {birth.a});
    auto name = body ? data_entity_name(*body, tables_) : std::nullopt;
    if (!name) return {};
    auto with = protocol::nbt::Tag::list(protocol::nbt::TagType::compound);
    with.push(std::move(*name));
    return command_feedback::translated("commands.summon.success", std::move(with));
}

void Sessions::late_replies(net::Outbox& out) {
    for (const auto& reply : std::exchange(late_replies_, {})) placement_reply(reply.request, reply.command, reply.result, out);
    for (auto& line : std::exchange(late_lines_, {})) {
        if (!players_.contains(line.peer)) continue;
        if (line.wait) late_lines_.push_back({line.peer, std::move(line.packet), line.wait - 1});
        else echo(line.peer, out).send(line.peer, std::move(line.packet));
    }
}

void Sessions::placement_reply(const PlacementRequest& request, const StoredPlacement& command,
                               const gameplay::PlacementResult& result, net::Outbox& outbox) {
    using enum gameplay::PlacementStatus;
    using namespace command_feedback;
    const auto& peer = request.sender;
    const bool fork = request.fork;
    const auto& function = request.function;
    const auto& labels = request.labels;
    if (labels.broadcast && result.operation && result.status == placed) {
        broadcast(wire_.system_chat(*operation_reply(*command.operation, result, labels, bundle_.protocol == 772)), outbox);
        return;
    }
    if (!peer || !players_.contains(*peer) || (fork && result.status != placed)) return;
    auto out = echo(*peer, outbox);
    if (!function.name.empty() && result.assigned()) {
        if (const auto value = function.resolve(result.value(false), result.gate() != 0))
            out.send(*peer, wire_.system_chat(function_result(function.name, *value)));
        return;
    }
    const auto modern = bundle_.protocol == 772;
    Tag reply;
    if (command.operation && result.operation) {
        const auto* language = config_.data && config_.data->packs ? &config_.data->packs->language() : nullptr;
        if (const auto line = operation_reply(*command.operation, result, labels, modern, language))
            out.send(*peer, wire_.system_chat(*line));
        return;
    }
    if (labels.success && result.status == placed) {
        out.send(*peer, wire_.system_chat(*labels.success));
        return;
    }
    if (command.effect) {
        if (result.status == placed)
            reply = Tag::string("Changed effects on " + std::to_string(result.changed) +
                                (result.changed == 1 ? " entity" : " entities"));
        else reply = red_line(translated(command.effect->duration ? "commands.effect.give.failed" :
                                         command.effect->id == ActorEffect::clear_all ? "commands.effect.clear.everything.failed"
                                                                                      : "commands.effect.clear.specific.failed"));
        out.send(*peer, wire_.system_chat(reply));
        return;
    }
    if (!command.actors.empty()) {
        if (result.status != placed) reply = red_line(translated("argument.entity.notfound.entity"));
        else if (result.changed == 1) reply = Tag::string("Killed one entity");
        else reply = numeric_arguments("commands.kill.success.multiple", {result.value(false)}, modern);
        out.send(*peer, wire_.system_chat(reply));
        return;
    }
    if (command.summon) {
        reply = result.status == placed ? Tag::string("Summoned new entity") :
                                        red_line(translated("commands.summon.failed"));
        out.send(*peer, wire_.system_chat(reply));
        return;
    }
    if (command.loot) {
        const auto& grant = *command.loot;
        if (result.status == placed) reply = loot_success(result.changed, result.single, tables_, wire_);
        else if (result.status == unchanged && grant.mode == LootGrant::Mode::insert) {
            const auto pos = block_of(grant.destination);
            reply = red_line(numeric_arguments("commands.item.target.not_a_container", {pos.x, pos.y, pos.z}, modern));
        } else reply = red_line(translated("commands.generic.failed"));
        out.send(*peer, wire_.system_chat(reply));
        return;
    }
    switch (result.status) {
    case placed:
        reply = command.fill
            ? numeric_arguments("commands.fill.success", {result.value(false)}, modern)
            : numeric_arguments("commands.setblock.success", {command.from.x, command.from.y, command.from.z}, modern);
        break;
    case unchanged: reply = translated(command.fill ? "commands.fill.failed" : "commands.setblock.failed"); break;
    case unloaded: reply = translated("argument.pos.unloaded"); break;
    case outside: reply = translated("argument.pos.outofworld"); break;
    case too_many:
        reply = numeric_arguments("commands.fill.toobig", {result.limit, static_cast<int>(command.volume())}, modern);
        break;
    case unavailable: return score_reply(peer, out, "Placement unavailable", true);
    case capacity: return score_reply(peer, out, "Placement result capacity exceeded", true);
    }
    if (result.status != placed) reply = red_line(std::move(reply));
    out.send(*peer, wire_.system_chat(reply));
}
} // namespace circuit::view
