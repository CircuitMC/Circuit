// SPDX-License-Identifier: AGPL-3.0-only
// Player and entity arguments of the commands a client sends.
#include "sessions.hpp"
#include "../server/entity_test.hpp"
#include "command_feedback.hpp"
#include "data_command.hpp"
#include "message_text.hpp"
#include "named_message.hpp"
#include "player_label.hpp"
#include "operation_feedback.hpp"
#include "../server/command_reader.hpp"
#include "../server/command_target.hpp"
#include "../server/entity_selector.hpp"
#include "../server/functions.hpp"
#include "../server/server_data.hpp"
#include <circuit/protocol/framing.hpp>
#include <circuit/runtime/engine.hpp>

namespace circuit::view {
using protocol::nbt::Tag;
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
    const auto refuse = [&](std::size_t cursor, server::CommandFailure failure) {
        failure.cursor = cursor;
        const bool modern = bundle_.protocol == 772;
        const auto reply = command_feedback::diagnostic(text, command_feedback::command_failure(failure, modern), modern);
        out.send(sender.id, wire_.system_chat(reply.message));
        if (reply.context) out.send(sender.id, wire_.system_chat(*reply.context));
    };
    const auto check = [&](std::size_t at, bool several, bool players) {
        if (at >= words.size() || !words[at].starts_with('@')) return false;
        auto fault = server::selector::check(words[at], tables_, several, players);
        if (!fault) return false;
        server::CommandFailure failure{std::string(fault->key), {}, fault->whole ? 0 : words[at].data() - text.data() + fault->offset};
        if (!fault->detail.empty()) failure.arguments.emplace_back(std::move(fault->detail));
        if (!fault->expected.empty()) failure.arguments.emplace_back(std::move(fault->expected));
        refuse(*failure.cursor, failure);
        return true;
    };
    for (const auto& argument : arguments)
        if (argument.root == words[0] && (argument.verb.empty() || (words.size() > 1 && words[1] == argument.verb)))
            return check(argument.at, argument.several, argument.players);
    if (words[0] == "tp" || words[0] == "teleport") {
        const bool moves = words.size() > 2;
        if (check(1, moves, false)) return true;
        if (words.size() != 3 || !words[2].starts_with('@')) return false;
        // Several destinations read as an argument of no known form.
        const auto fault = server::selector::check(words[2], tables_, false, false);
        if (!fault || fault->key != "argument.entity.toomany") return check(2, false, false);
        refuse(words[2].data() - text.data(), {"command.unknown.argument"});
        return true;
    }
    if ((words[0] == "data" || words[0] == "item" || (words[0] == "loot" && words.size() > 1 && words[1] == "replace")) &&
        words.size() > 3 && words[2] == "entity") return check(3, words[0] != "data", false);
    return false;
}

std::optional<std::vector<server::EntityTarget>> Sessions::selected(const Player& sender, std::string_view token,
                                                                    const server::selector::Selector& parsed) const {
    if (!selecting_) return {};
    const auto roster = command_roster(token);
    std::size_t visits = max_visits;
    server::selector::World world{tables_, *selecting_, roster, config_.data && config_.data->packs ? &*config_.data->packs : nullptr,
                                  selector_scores(token), static_cast<std::uint64_t>(selecting_->time()) * 64 + ++selections_};
    world.read_player = [&](contracts::PlayerKey key, std::string_view field) -> std::optional<protocol::nbt::Tag> {
        const auto found = online_.find({key.hi, key.lo});
        if (found == online_.end()) return {};
        const auto& target = players_.at(found->second);
        const auto inventory = current_roster(target) ? command_inventory(target, *selecting_, true) : std::nullopt;
        if (!inventory) return {};
        return player_data_source(*inventory, target.held, true, field, tables_, wire_);
    };
    std::optional<server::PredicateWorld> facts;
    if (!parsed.predicates.empty() && world.packs && config_.data->game) {
        facts.emplace(bundle_, *selecting_, *world.packs, *config_.data->game, wire_, roster, selector_scores(token));
        facts->read_player = world.read_player;
        facts->day_time = selecting_->globals().day_time;
        world.approves = [&](std::string_view id, const server::EntityTarget& ref, contracts::Vec3 at) -> std::optional<bool> {
            const auto it = facts->game.predicates.find(id);
            if (it == facts->game.predicates.end()) return {};
            facts->draw = world.draw ^ ref.uuid.low;
            return server::test_predicate(*it->second, *facts, ref, ref.dimension, at);
        };
    }
    const auto key = sender.key();
    auto found = server::selector::match(parsed, world, sender.dimension, sender.position,
                                         server::EntityTarget{sender.dimension, {}, {key.hi, key.lo}}, visits);
    if (!found) return {};
    return std::move(*found);
}

std::vector<contracts::PlayerKey> Sessions::audience(const Player& sender, std::string_view token) const {
    if (!token.starts_with('@') || server::valid_player_selector(token, true))
        return server::select_command_audience(token, sender.key(), command_roster(token), selector_scores(token));
    std::size_t end{};
    const auto parsed = server::selector::read(token, tables_, end);
    std::vector<contracts::PlayerKey> players;
    if (!parsed || end != token.size()) return players;
    if (const auto found = selected(sender, token, *parsed))
        for (const auto& ref : *found)
            if (!ref.id.value) players.push_back({ref.uuid.high, ref.uuid.low});
    return players;
}

std::expected<std::optional<Tag>, server::CommandFailure> Sessions::named_message(const Player& sender, std::string_view text,
                                                                                std::size_t start) const {
    const bool modern = bundle_.protocol == 772;
    return expand_message(text, start, tables_, [&](std::string_view token, const server::selector::Selector& parsed)
            -> std::optional<std::vector<Tag>> {
        const auto found = selected(sender, token, parsed);
        if (!found) return {};
        std::vector<Tag> names;
        for (const auto& who : *found) {
            std::optional<Tag> name;
            if (!who.id.value) {
                const auto player = online_.find({who.uuid.high, who.uuid.low});
                if (player != online_.end()) name = display_name(players_.at(player->second), modern);
            } else if (const auto entity = selecting_->entity(who.dimension, who.id)) {
                name = data_entity_name(*entity, tables_);
                if (name && scores_) name = entity_label(&scores_->board(), {who.uuid.high, who.uuid.low}, std::move(*name));
            }
            if (!name) return {};
            names.push_back(std::move(*name));
        }
        return names;
    });
}

std::expected<std::optional<Tag>, server::CommandFailure>
expand_message(std::string_view text, std::size_t start, const protocol::ContentTables& tables, const MessageNames& resolve) {
    const auto body = text.substr(start);
    std::vector<Tag> pieces;
    std::string_view prefix;
    std::size_t cursor{}, bytes{};
    bool any{};
    for (auto at = body.find('@'); at != body.npos; at = body.find('@', at)) {
        // Any other letter leaves the text as it is.
        if (at + 1 == body.size() || !std::string_view("apnres").contains(body[at + 1])) {
            ++at;
            continue;
        }
        std::size_t size{};
        const auto parsed = server::selector::read(body.substr(at), tables, size);
        if (!parsed) {
            const auto& fault = parsed.error();
            server::CommandFailure failure{fault.key, {}, fault.whole ? 0 : start + at + fault.offset};
            if (!fault.detail.empty()) failure.arguments.emplace_back(fault.detail);
            if (!fault.expected.empty()) failure.arguments.emplace_back(fault.expected);
            return std::unexpected(std::move(failure));
        }
        auto found = resolve(body.substr(at, size), *parsed);
        if (!found) return std::unexpected(server::CommandFailure{"command.unknown.argument", {}, start + at});
        if (!any) prefix = body.substr(0, at);
        else if (at > cursor) pieces.push_back(Tag::string(std::string(body.substr(cursor, at - cursor))));
        any = true;
        std::vector<Tag> names;
        for (auto& name : *found) {
            if (!names.empty()) {
                auto separator = Tag::compound();
                separator.set("color", Tag::string("gray"));
                separator.set("text", Tag::string(", "));
                names.push_back(std::move(separator));
            }
            protocol::Writer encoded;
            protocol::nbt::write_network(encoded, name);
            bytes += encoded.size();
            if (bytes > protocol::FrameLimits{}.max_frame / 2)
                return std::unexpected(server::CommandFailure{"Message too large.", {}, {}});
            names.push_back(std::move(name));
        }
        if (names.empty()) pieces.push_back(Tag::string(""));
        else if (names.size() == 1) pieces.push_back(std::move(names.front()));
        else pieces.push_back(message_text::expanded("", std::move(names)));
        cursor = at = at + size;
    }
    if (!any) return std::nullopt;
    if (cursor < body.size()) pieces.push_back(Tag::string(std::string(body.substr(cursor))));
    return message_text::expanded(prefix, std::move(pieces));
}
} // namespace circuit::view
