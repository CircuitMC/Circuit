// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "avatar.hpp"
#include "command_feedback.hpp"
#include "transfer.hpp"
#include "../server/command_target.hpp"
#include <format>

namespace circuit::view {

void Sessions::console_transfer(std::string_view text, net::Outbox& out) {
    if (config_.console_reply) transfer_command(nullptr, text, out);
}

void Sessions::transfer_command(Player* sender, std::string_view text, net::Outbox& out) {
    using namespace command_feedback;
    if (sender && permission(*sender) < 3) return;
    const auto modern = bundle_.protocol == 772;
    const auto fail = [&](const CommandError& error, std::string_view reason) {
        if (!sender) return config_.console_reply(reason);
        const auto response = diagnostic(text, error, modern);
        out.send(sender->id, wire_.system_chat(response.message));
        if (response.context) out.send(sender->id, wire_.system_chat(*response.context));
    };
    const auto request = transfer::parse(text, modern);
    if (!request) return fail(request.error(), "Invalid transfer arguments");
    const auto target = request->recipients;
    std::vector<contracts::PlayerKey> audience;
    if (target.empty()) {
        if (!sender) return config_.console_reply("A player is required to run this command here");
        audience.push_back(sender->key());
    } else {
        const auto roster = command_roster(target);
        if (sender) {
            audience = server::select_command_audience(target, sender->key(), roster, selector_scores(target));
        } else if (target.starts_with('@')) {
            const auto matches = server::match_player_selector(target, std::nullopt, roster, true, true, {},
                                                               selector_scores(target));
            if (matches) for (const auto* match : *matches) audience.push_back(match->key);
        } else if (const auto* named = server::command_player_named(target, roster)) {
            audience.push_back(named->key);
        }
    }
    if (audience.empty()) return fail({translated("argument.entity.notfound.player")}, "No player was found");
    const auto player = [&](contracts::PlayerKey key) -> const Player& {
        return players_.at(online_.at({key.hi, key.lo}));
    };
    // One immutable packet for the whole selection. The client initiates
    // the change of server and the normal disconnect path closes its peer.
    const auto frame = out.share(wire_.transfer(protocol::State::play, request->host, request->port));
    for (const auto key : audience) out.send(player(key).id, frame);
    const bool one = audience.size() == 1;
    if (!sender) {
        const auto name = one ? player(audience.front()).profile.name : std::format("{} players", audience.size());
        return config_.console_reply(std::format("Transferring {} to {}:{}", name, request->host, request->port));
    }
    auto arguments = Tag::list(TagType::compound);
    const auto wrap = [&](Tag value) {
        auto item = Tag::compound();
        item.set("", std::move(value));
        arguments.push(std::move(item));
    };
    if (one) arguments.push(display_name(player(audience.front()), modern));
    else wrap(Tag::int_(static_cast<std::int32_t>(audience.size())));
    wrap(Tag::string(request->host));
    wrap(Tag::int_(request->port));
    out.send(sender->id, wire_.system_chat(translated(one ? "commands.transfer.success.single" :
        "commands.transfer.success.multiple", std::move(arguments))));
}

} // namespace circuit::view
