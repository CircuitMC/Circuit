// SPDX-License-Identifier: AGPL-3.0-only
// Player and entity arguments of the commands a client sends.
#include "sessions.hpp"
#include "command_feedback.hpp"
#include "data_command.hpp"
#include "operation_feedback.hpp"
#include "../server/command_reader.hpp"
#include "../server/command_target.hpp"
#include "../server/entity_selector.hpp"
#include "../server/functions.hpp"
#include "../server/server_data.hpp"
#include <circuit/runtime/engine.hpp>

namespace circuit::view {
namespace {
constexpr std::size_t max_visits = 65536;

// Where a command takes a name or a selector.
struct Argument {
    std::string_view root, verb;
    std::size_t at;
    bool several, players;
};
constexpr Argument arguments[]{
    {"give", "", 1, true, true}, {"clear", "", 1, true, true}, {"tellraw", "", 1, true, true}, {"title", "", 1, true, true},
    {"msg", "", 1, true, true}, {"tell", "", 1, true, true}, {"w", "", 1, true, true}, {"stopsound", "", 1, true, true},
    {"spawnpoint", "", 1, true, true}, {"gamemode", "", 2, true, true}, {"recipe", "", 2, true, true},
    {"advancement", "", 2, true, true}, {"dialog", "", 2, true, true}, {"loot", "give", 2, true, true},
    {"xp", "add", 2, true, true}, {"xp", "set", 2, true, true}, {"xp", "query", 2, false, true},
    {"experience", "add", 2, true, true}, {"experience", "set", 2, true, true}, {"experience", "query", 2, false, true},
    {"playsound", "", 3, true, true}, {"transfer", "", 3, true, true},
    {"kill", "", 1, true, false}, {"effect", "", 2, true, false}, {"rotate", "", 1, false, false},
    {"attribute", "", 1, false, false}, {"spectate", "", 1, false, false}, {"team", "join", 3, true, false},
    {"team", "leave", 2, true, false},
};
} // namespace

bool Sessions::refuse_target(const Player& sender, std::string_view text, std::span<const std::string_view> words, net::Outbox& out) const {
    if (words.empty()) return false;
    const auto check = [&](std::size_t at, bool several, bool players) {
        if (at >= words.size() || !words[at].starts_with('@')) return false;
        auto fault = server::selector::check(words[at], tables_, several, players);
        if (!fault) return false;
        server::CommandFailure failure{std::string(fault->key), {}, fault->whole ? 0 : words[at].data() - text.data() + fault->offset};
        if (!fault->detail.empty()) failure.arguments.emplace_back(std::move(fault->detail));
        if (!fault->expected.empty()) failure.arguments.emplace_back(std::move(fault->expected));
        const bool modern = bundle_.protocol == 772;
        const auto reply = command_feedback::diagnostic(text, command_feedback::command_failure(failure, modern), modern);
        out.send(sender.id, wire_.system_chat(reply.message));
        if (reply.context) out.send(sender.id, wire_.system_chat(*reply.context));
        return true;
    };
    for (const auto& argument : arguments)
        if (argument.root == words[0] && (argument.verb.empty() || (words.size() > 1 && words[1] == argument.verb)))
            return check(argument.at, argument.several, argument.players);
    if (words[0] == "tp" || words[0] == "teleport") {
        const bool moves = words.size() > 2;
        return check(1, moves, false) || (words.size() == 3 && check(2, false, false));
    }
    if ((words[0] == "data" || words[0] == "item") && words.size() > 3 && words[2] == "entity") return check(3, words[0] == "item", false);
    return false;
}

std::vector<contracts::PlayerKey> Sessions::audience(const Player& sender, std::string_view token) const {
    const auto roster = command_roster(token);
    if (!token.starts_with('@') || server::valid_player_selector(token, true))
        return server::select_command_audience(token, sender.key(), roster, selector_scores(token));
    std::size_t end{}, visits = max_visits;
    const auto parsed = server::selector::read(token, tables_, end);
    if (!parsed || end != token.size() || !selecting_) return {};
    server::selector::World world{tables_, *selecting_, roster, config_.data && config_.data->packs ? &*config_.data->packs : nullptr,
                                  selector_scores(token), static_cast<std::uint64_t>(selecting_->time()) * 64 + ++selections_};
    world.read_player = [&](contracts::PlayerKey key, std::string_view field) -> std::optional<protocol::nbt::Tag> {
        const auto found = online_.find({key.hi, key.lo});
        if (found == online_.end()) return {};
        const auto& target = players_.at(found->second);
        const auto inventory = current_roster(target) ? command_inventory(target, *selecting_) : std::nullopt;
        if (!inventory) return {};
        return player_data_source(*inventory, target.held, true, field, tables_, wire_);
    };
    const auto key = sender.key();
    const auto found = server::selector::match(*parsed, world, sender.dimension, sender.position,
                                               server::EntityTarget{sender.dimension, {}, {key.hi, key.lo}}, visits);
    std::vector<contracts::PlayerKey> players;
    if (found)
        for (const auto& ref : *found)
            if (!ref.id.value) players.push_back({ref.uuid.high, ref.uuid.low});
    return players;
}
} // namespace circuit::view
