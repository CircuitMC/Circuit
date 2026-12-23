// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "waypoint_targets.hpp"
#include "command_feedback.hpp"
#include <algorithm>

namespace circuit::view {

void Sessions::waypoint_command(Player& sender, std::string_view text, std::span<const std::string_view> args,
                                const runtime::Engine& engine, net::Outbox& out) {
    using namespace command_feedback;
    namespace edit = waypoint_edit;
    if (permission(sender) < 2 || !current_roster(sender) || !avatars() ||
        config_.chunk_projection != ChunkProjection::current || illegal_chat_text(text)) return;
    const auto fail = [&](const CommandError& reason) {
        const auto error = diagnostic(text, reason, true);
        out.send(sender.id, wire_.system_chat(error.message));
        if (error.context) out.send(sender.id, wire_.system_chat(*error.context));
    };
    const auto players = command_roster(text);
    const auto source = std::ranges::find(players, sender.key(), &server::CommandPlayer::key);
    if (source == players.end()) return fail({translated("argument.entity.notfound.entity")});
    const auto* board = scores_ ? &scores_->board() : nullptr;
    if (args.size() == 2 && args[0] == "waypoint" && args[1] == "list") {
        out.send(sender.id, wire_.system_chat(edit::directory(engine, sender.dimension, players, board, commands_)));
        return;
    }
    auto request = edit::parse(text, args);
    if (!request) return fail(request.error());
    auto subject = edit::resolve(engine, request->target, players, *source, board, commands_);
    if (!subject) return fail(subject.error());
    auto& change = request->effect;
    change.player = subject->player;
    change.entity = subject->actor;
    const bool receive = change.action == contracts::WaypointChange::Action::receive;
    if (receive && change.entity.value) return fail({edit::missing_attribute(*request, subject->name)});
    if (request->query != edit::Query::change) {
        const auto value = subject->range(receive, request->query == edit::Query::base);
        out.send(sender.id, wire_.system_chat(edit::feedback(*request, std::move(subject->name), value)));
        return;
    }
    if (request->reset) change.range = change.entity.value ? 0. : contracts::LocatorSettings::limit;
    if (!change.valid()) return fail({translated("argument.waypoint.invalid")});
    const auto admission = commands_.admit(change, subject->level);
    if (!admission) {
        out.send(sender.id, wire_.system_chat(protocol::nbt::colored_text("Command queue is full.", "red")));
        return;
    }
    auto reply = edit::feedback(*request, std::move(subject->name), change.range);
    PlayerNotice notice{*admission, *admission, sender.id, wire_.system_chat(reply), PlayerNotice::Kind::waypoint};
    if (!request->range() && !change.entity.value) {
        const auto online = online_.find({change.player.hi, change.player.lo});
        if (online != online_.end()) notice.target = online->second;
    }
    if (!request->range() && change.entity.value) notice.transmitter = {subject->level, change.entity};
    player_notices_.push_back(std::move(notice));
}
} // namespace circuit::view
