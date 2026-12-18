// SPDX-License-Identifier: AGPL-3.0-only
#include "score_command.hpp"
#include <circuit/auth/json.hpp>
#include <algorithm>
#include <charconv>

namespace circuit::server {
namespace {
using Text = std::string_view;
using Reply = std::expected<ScoreReply, ScoreError>;
using enum ScoreError;

struct Words {
    Text rest;
    Text take() {
        const auto field = rest.substr(0, rest.find(' '));
        rest.remove_prefix(field.size());
        while (rest.starts_with(' ')) rest.remove_prefix(1);
        return field;
    }
};

Reply reply(ScoreResult result) {
    if (!result) return std::unexpected(result.error());
    return ScoreReply{*result};
}

std::optional<ScoreOperation> operation(Text s) {
    using enum ScoreOperation;
    if (s == "=") return assign;
    if (s == "+=") return add;
    if (s == "-=") return subtract;
    if (s == "*=") return multiply;
    if (s == "/=") return divide;
    if (s == "%=") return modulo;
    if (s == "<") return minimum;
    if (s == ">") return maximum;
    if (s == "><") return swap;
    return {};
}

std::optional<std::size_t> slot(Text name) {
    static constexpr Text slots[]{
        "list", "sidebar", "below_name", "sidebar.team.black", "sidebar.team.dark_blue",
        "sidebar.team.dark_green", "sidebar.team.dark_aqua", "sidebar.team.dark_red",
        "sidebar.team.dark_purple", "sidebar.team.gold", "sidebar.team.gray", "sidebar.team.dark_gray",
        "sidebar.team.blue", "sidebar.team.green", "sidebar.team.aqua", "sidebar.team.red",
        "sidebar.team.light_purple", "sidebar.team.yellow", "sidebar.team.white"
    };
    static_assert(std::size(slots) == Scoreboard::slot_count);
    const auto it = std::ranges::find(slots, name);
    if (it == std::end(slots)) return {};
    return it - std::begin(slots);
}

std::optional<std::string> component(Text text) {
    // The common literal subset of the two component grammars.
    const auto parsed = auth::Json::parse(text, 2);
    if (!parsed) return {};
    if (parsed->kind() == auth::Json::Kind::string) return parsed->as_string();
    if (parsed->kind() == auth::Json::Kind::object && parsed->members().size() == 1)
        if (const auto* value = parsed->string("text")) return *value;
    return {};
}

using Parsed = std::expected<ScoreRequest, ScoreError>;
using Mutation = contracts::ScoreMutation;

Parsed objectives(Words fields) {
    const auto verb = fields.take();
    const std::string id(fields.take());
    if (verb == "list" && id.empty()) return ScoreQuery{ScoreQuery::objectives};
    if (id.empty()) return std::unexpected(syntax);
    if (verb == "setdisplay") {
        const auto pos = slot(id);
        if (!pos) return std::unexpected(invalid_slot);
        const auto name = fields.take();
        if (!fields.rest.empty()) return std::unexpected(syntax);
        if (!name.empty() && !Scoreboard::valid_objective(name)) return std::unexpected(invalid_name);
        return Mutation{Mutation::Display{static_cast<std::uint8_t>(*pos),
                                         name.empty() ? std::nullopt : std::optional<std::string>(name)}};
    }
    if (!Scoreboard::valid_objective(id)) return std::unexpected(invalid_name);
    if (verb == "remove" && fields.rest.empty()) return Mutation{Mutation::Remove{id}};
    if (verb == "add" && fields.take() == "dummy") {
        if (fields.rest.empty()) return Mutation{Mutation::Create{id, id}};
        const auto display = component(fields.rest);
        if (!display || !Scoreboard::valid_display(*display)) return std::unexpected(invalid_text);
        return Mutation{Mutation::Create{id, *display}};
    }
    if (verb == "modify") {
        const auto kind = fields.take();
        if (kind == "displayname") {
            const auto display = component(fields.rest);
            if (!display || !Scoreboard::valid_display(*display)) return std::unexpected(invalid_text);
            return Mutation{Mutation::Rename{id, *display}};
        }
        if (kind == "rendertype" && (fields.rest == "integer" || fields.rest == "hearts"))
            return Mutation{Mutation::Render{id, fields.rest == "hearts"}};
    }
    return std::unexpected(syntax);
}

Parsed players(Words fields, ScoreSource source) {
    const auto resolve = [source](Text holder) {
        if (holder == "@s") return source.player;
        const auto* player = command_player_named(holder, source.online);
        return player ? player->name : holder;
    };
    const auto verb = fields.take();
    if (verb == "list" && fields.rest.empty()) return ScoreQuery{ScoreQuery::holders};
    const auto holder = resolve(fields.take());
    if (!Scoreboard::valid_holder(holder)) return std::unexpected(invalid_name);
    if (verb == "list" && fields.rest.empty()) return ScoreQuery{ScoreQuery::holder_scores, std::string(holder)};
    const auto objective = fields.take();
    if (verb == "reset" && objective.empty()) return Mutation{Mutation::Reset{std::string(holder), {}}};
    if (!Scoreboard::valid_objective(objective)) return std::unexpected(invalid_name);
    if (verb == "reset" && fields.rest.empty())
        return Mutation{Mutation::Reset{std::string(holder), std::string(objective)}};
    if (verb == "get" && fields.rest.empty())
        return ScoreQuery{ScoreQuery::get, std::string(holder), std::string(objective)};
    if (verb == "operation") {
        const auto op = operation(fields.take());
        const auto from = resolve(fields.take());
        const auto other = fields.take();
        if (!op || !fields.rest.empty()) return std::unexpected(syntax);
        if (!Scoreboard::valid_holder(from) || !Scoreboard::valid_objective(other)) return std::unexpected(invalid_name);
        return Mutation{Mutation::Operate{{holder, objective}, *op, {from, other}}};
    }
    if (fields.rest.empty()) return std::unexpected(syntax);
    std::int32_t value{};
    const auto* end = fields.rest.data() + fields.rest.size();
    const auto [ptr, ec] = std::from_chars(fields.rest.data(), end, value);
    if (ec != std::errc{} || ptr != end) return std::unexpected(syntax);
    if (verb == "set") return Mutation{Mutation::Set{{holder, objective}, value}};
    if (value < 0) return std::unexpected(syntax);
    if (verb == "add" || verb == "remove")
        return Mutation{Mutation::Add{{holder, objective}, verb == "add" ? value : -value}};
    return std::unexpected(syntax);
}
} // namespace

Parsed parse_score_command(Text command, ScoreSource source) {
    if (!source.allowed) return std::unexpected(denied);
    if (command.size() > 1024 || std::ranges::any_of(command, [](unsigned char c) { return c < 32 || c == 127; }))
        return std::unexpected(syntax);
    Words fields{command};
    if (fields.take() != "scoreboard") return std::unexpected(syntax);
    const auto branch = fields.take();
    if (branch == "objectives") return objectives(fields);
    if (branch == "players") return players(fields, source);
    return std::unexpected(syntax);
}

Reply score_query(const Scoreboard& board, const ScoreQuery& query) {
    ScoreReply out;
    switch (query.kind) {
    case ScoreQuery::get:
        return reply(board.get({query.holder, query.objective}));
    case ScoreQuery::objectives:
        for (const auto& [name, _] : board.objectives()) out.names.push_back(name);
        break;
    case ScoreQuery::holders:
        out.names = board.holders();
        break;
    case ScoreQuery::holder_scores:
        for (const auto& [name, obj] : board.objectives()) {
            const auto it = obj.scores.find(query.holder);
            if (it != obj.scores.end()) out.scores.emplace_back(name, it->second);
        }
        break;
    }
    out.result = static_cast<std::int32_t>(out.names.size() + out.scores.size());
    return out;
}

Reply run_score_command(Scoreboard& board, Text command, ScoreSource source) {
    auto parsed = parse_score_command(command, source);
    if (!parsed) return std::unexpected(parsed.error());
    if (const auto* change = std::get_if<Mutation>(&*parsed)) return reply(board.apply(*change));
    return score_query(board, std::get<ScoreQuery>(*parsed));
}
} // namespace circuit::server
