// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "avatar.hpp"
#include <cmath>
#include <stdexcept>

namespace circuit::view {
using namespace contracts;
bool Sessions::teleport_ready(const Player& p) const {
    const auto& c = clients_.at(p.id);
    if (!c.initialized || c.first_vitals || !c.avatar || !c.avatar->previous || c.teleport == INT32_MAX ||
        c.turn_after_load || c.committed_position || c.correction || c.motion || c.moving || c.camera ||
        c.window || c.dragging || c.digging || c.hit || !c.acknowledgements.empty() || c.pending_hands ||
        c.avatar->use || c.avatar->fruit || c.avatar->respawning || c.avatar->pending_death) return false;
    const auto& old = *c.avatar->previous;
    // Getting up and getting off change more than the player.
    return !old.living.dead && !old.awaiting_credits && !old.sleeping_at && !old.vehicle.value && old.dimension == p.dimension && old.game_mode == p.profile.game_mode &&
           old.held == p.held && std::fmod(old.yaw, 360.f) == p.yaw && old.pitch == p.pitch;
}

bool Sessions::can_commit_teleports() const {
    return commands_.size() && teleport_group({});
}

// Match the same complete command sequence before draining and again
// after the engine has accepted it. No second queue or ticket index.
bool Sessions::teleport_group(std::span<const Command> admitted) const {
    if (!avatars() || (!config_.allow_local_commands && !config_.access) || config_.chunk_projection != ChunkProjection::current ||
        ticking_.rate != 20 || ticking_.frozen || ticking_.steps || !published_ || *published_ == UINT64_MAX ||
        prefix_ || actions_.empty() || !reports_.empty()) return false;

    std::size_t count{};
    auto next = settled_admission_;
    // A column change removes both previous tickets and submits the new
    // pair immediately before the corresponding player presence.
    const RemoveTicket* removals[2]{};
    const AddTicket* added[2]{};
    unsigned tickets{};
    DimensionId ticket_world{};
    const auto check = [&](std::uint64_t id, const CommandBody& body, DimensionId dimension) {
        if (id != next++ || !valid_dimension(static_cast<std::uint8_t>(dimension)) || !projects(dimension)) return false;
        if (!tickets) ticket_world = dimension;
        if (dimension != ticket_world) return false;
        if (const auto* remove = contracts::get_if<RemoveTicket>(&body)) {
            if (tickets >= 2) return false;
            removals[tickets++] = remove;
            return true;
        }
        if (const auto* add = contracts::get_if<AddTicket>(&body)) {
            if (tickets < 2 || tickets >= 4) return false;
            added[tickets++ - 2] = add;
            return true;
        }
        const auto* presence = contracts::get_if<PlayerPresence>(&body);
        if (!presence || (tickets && tickets != 4)) return false;
        const auto action = actions_.find(id);
        if (action == actions_.end() || !action->second.teleport || !action->second.local_teleport) return false;
        const auto* p = find(action->second.id);
        if (!p || p->dimension != dimension || !p->awaiting_position || p->presence_dirty || !teleport_ready(*p) ||
            *presence != PlayerPresence{p->key(), p->position, p->profile.game_mode == 3, true, p->held}) return false;
        const auto& c = clients_.at(p->id);
        const auto center = chunk_of(block_of(p->position));
        const bool moved = center != chunk_of(block_of(c.avatar->previous->position));
        if (!c.awaiting_resume || moved != (tickets == 4)) return false;
        if (moved && (removals[0]->ticket != p->ticket || removals[1]->ticket != p->ticket + 1 ||
            *added[0] != AddTicket{p->ticket, center, config_.view_distance, TicketType::player_loading, 31} ||
            *added[1] != AddTicket{p->ticket + 1, center, 0, TicketType::player_simulation,
                                   static_cast<std::uint8_t>(31 - config_.simulation_distance)})) return false;
        ++count;
        tickets = 0;
        return true;
    };
    if (admitted.empty()) {
        if (!commands_.all_pending(check)) return false;
    } else {
        for (const auto& input : admitted)
            if (!check(input.admission, input.body, input.dimension)) return false;
    }
    return !tickets && count == actions_.size() && next == commands_.next_admission();
}

// The world has already moved on. Whatever differs from a plain relocation
// is left to the publication of the closed tick, which shows the new state.
void Sessions::commit_teleports(std::span<const Command> admitted, const runtime::CommandPrefix& receipt,
                                net::Outbox& out) {
    const auto wrong = [&](const char* what) {
        const std::logic_error error(what);
        if (!recover(error, "an early teleport")) throw error;
    };
    if (admitted.empty() || commands_.size() || !teleport_group(admitted) ||
        receipt.target != *published_ + 1 || receipt.first_root)
        return wrong("unexpected teleport command group");

    // No recipient can see a success before the entire verdict is known.
    bool accepted = true, plain = receipt.slots.empty() && receipt.scores.empty() && receipt.bossbars.empty() &&
                                  receipt.command_storage.empty();
    std::size_t verdicts{};
    for (const auto& e : receipt.events) {
        // A relocation can have consequences, as for a player who slept.
        if (e.key.seq && verdicts && e.key.tick == receipt.target && e.key.phase == Phase::commands && e.key.root == verdicts - 1) {
            plain = false;
            continue;
        }
        const auto i = verdicts++;
        if (i >= admitted.size() || e.key != OrderKey{receipt.target, Phase::commands, i, 0} ||
            e.dimension != admitted[i].dimension || e.pos != BlockPos{} || e.a != admitted[i].admission || e.c ||
            (e.kind != TraceKind::command_rejected && (e.kind != TraceKind::command_applied || e.b)))
            return wrong("invalid teleport verdict");
        accepted &= e.kind == TraceKind::command_applied;
    }
    if (verdicts != admitted.size()) return wrong("missing teleport verdict");
    if (!accepted || !plain) return;
    auto& closed = prefix_.emplace();
    closed.target = receipt.target;
    closed.admission = admitted.back().admission;
    closed.roots = admitted.size();
    closed.records = receipt.events.size();
    closed.last = receipt.events.back();

    for (const auto& [_, action] : actions_) {
        auto& p = players_.at(action.id);
        send_position(p, out);
        clients_.at(action.id).committed_position = true;
    }
}
} // namespace circuit::view
