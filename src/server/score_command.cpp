// SPDX-License-Identifier: AGPL-3.0-only
#include "score_command.hpp"
#include <circuit/auth/json.hpp>
#include <algorithm>
#include <charconv>
#include <utility>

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

struct Binding {
    bool syntax_only{};
    std::vector<Text> targets{}, sources{};
};

Parsed players(Words fields, ScoreSource source, Binding* batch) {
    const auto verb = fields.take();
    if (verb == "list" && fields.rest.empty()) return ScoreQuery{ScoreQuery::holders};
    const auto resolve = [&](Text token, bool multiple, bool operand = false) -> Text {
        if (!token.starts_with('@') || token == "@s") return resolve_score_holder(token, source);
        if (!batch) return {};
        if (batch->syntax_only) return valid_player_selector(token, multiple) ? Text{"_"} : Text{};
        if (!multiple) return resolve_score_holder(token, source);
        auto& selected = operand ? batch->sources : batch->targets;
        selected = select_player_names(token, source.player, source.online, true, source.allow_position,
                                             source.origin, source.scores, source.dimension);
        return selected.empty() ? Text{} : selected.front();
    };
    const auto token = fields.take();
    const auto holder = resolve(token, verb != "list" && verb != "get");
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
        const auto source_token = fields.take();
        const auto from = resolve(source_token, true, true);
        const auto other = fields.take();
        if (!op || !fields.rest.empty()) return std::unexpected(syntax);
        // A faulting operation creates zero records for the current pair.
        // Do not guess where a multi-pair operation would stop.
        if (*op == ScoreOperation::divide || *op == ScoreOperation::modulo) {
            for (const auto name : {token, source_token})
                if (name.starts_with('@') && !valid_player_selector(name, false)) return std::unexpected(syntax);
        }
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
Parsed parse(Text command, ScoreSource source, Binding* batch) {
    if (!source.allowed) return std::unexpected(denied);
    if (command.size() > 1024 || std::ranges::any_of(command, [](unsigned char c) { return c < 32 || c == 127; }))
        return std::unexpected(syntax);
    Words fields{command};
    if (fields.take() != "scoreboard") return std::unexpected(syntax);
    const auto branch = fields.take();
    if (branch == "objectives") return objectives(fields);
    if (branch == "players") return players(fields, source, batch);
    return std::unexpected(syntax);
}

// Construct the first operation in a new target row using the first source.
Mutation retarget(const Mutation& mutation, Text name) {
    using M = Mutation;
    if (const auto* set = std::get_if<M::Set>(&mutation.write))
        return {M::Set{{name, set->key.objective()}, set->value}};
    if (const auto* add = std::get_if<M::Add>(&mutation.write))
        return {M::Add{{name, add->key.objective()}, add->delta}};
    if (const auto* reset = std::get_if<M::Reset>(&mutation.write))
        return {M::Reset{std::string(name), reset->objective}};
    const auto& op = std::get<M::Operate>(mutation.write);
    return {M::Operate{{name, op.target.objective()}, op.op, op.source}};
}
} // namespace

std::string_view resolve_score_holder(Text token, ScoreSource source) {
    if (!source.allowed) return {};
    if (token == "@s") return source.player;
    if (token.starts_with('@')) {
        const auto names = select_player_names(token, source.player, source.online, false, source.allow_position,
                                             source.origin, source.scores, source.dimension);
        return names.size() == 1 ? names.front() : Text{};
    }
    const auto* player = command_player_named(token, source.online);
    return player ? player->name : token;
}

Parsed parse_score_command(Text command, ScoreSource source) {
    return parse(command, source, nullptr);
}

namespace {
Parsed check_score_statement(Text command) {
    // Only the grammar matters while reading a pack. Never persist the
    // placeholder used for syntax validation in a function or replay.
    Binding syntax{true, {}};
    return parse(command, {true, "_"}, &syntax);
}
} // namespace

bool valid_score_write(Text command) {
    const auto request = check_score_statement(command);
    return request && std::holds_alternative<Mutation>(*request);
}

bool valid_score_statement(Text command) {
    return check_score_statement(command).has_value();
}

std::expected<ScoreBatch, ScoreError> parse_score_batch(Text command, ScoreSource source) {
    Binding batch;
    auto request = parse(command, source, &batch);
    if (!request) return std::unexpected(request.error());
    if (auto* query = std::get_if<ScoreQuery>(&*request)) return std::move(*query);
    const auto rows = std::max<std::size_t>(1, batch.targets.size());
    const auto sources = std::max<std::size_t>(1, batch.sources.size());
    if (rows > max_score_targets / sources) return std::unexpected(capacity);
    if (!std::ranges::all_of(batch.targets, Scoreboard::valid_holder) ||
        !std::ranges::all_of(batch.sources, Scoreboard::valid_holder)) return std::unexpected(invalid_name);
    ScoreWrites writes;
    writes.sources = sources;
    auto& entries = writes.entries;
    entries.reserve(rows * sources);
    for (std::size_t i = 0; i < rows; ++i) {
        if (!i) entries.push_back(std::move(std::get<Mutation>(*request)));
        else entries.push_back(retarget(entries.front(), batch.targets[i]));
        if (sources == 1) continue;
        // Keep keys, not score values. A source may have been written by
        // any earlier pair, including one within this row.
        const auto& op = std::get<Mutation::Operate>(entries.back().write);
        for (std::size_t j = 1; j < sources; ++j)
            entries.push_back({Mutation::Operate{op.target, op.op, {batch.sources[j], op.source.objective()}}});
    }
    return writes;
}

bool fits_score_group(const Scoreboard& board, const ScoreWrites& writes, std::uint64_t pending) {
    const auto& group = writes.entries;
    if (group.empty() || !writes.sources || group.size() % writes.sources) return false;
    if (group.size() == 1 || std::holds_alternative<Mutation::Reset>(group.front().write)) return true;
    // A prior operation may have created two entries even on failure.
    // Include uncommitted entries after a frozen queue drains.
    const auto room = Scoreboard::max_scores - board.size();
    const auto* op = std::get_if<Mutation::Operate>(&group.front().write);
    const auto bound = group.size() / writes.sources + (op ? writes.sources : 0);
    if (room >= bound && pending <= (room - bound) / 2) return true;
    if (pending) return false;

    // Visit each axis once, not every pair. Near the limit count the union
    // of absent keys, including when both axes use the same objective.
    std::vector<std::pair<Text, Text>> missing;
    const auto count = [&](const contracts::ScoreKey& key) {
        if (board.get({key.holder(), key.objective()}) == std::unexpected(ScoreError::missing_score))
            missing.emplace_back(key.holder(), key.objective());
    };
    for (std::size_t i = 0; i < group.size(); i += writes.sources) {
        const auto& write = group[i].write;
        if (const auto* set = std::get_if<Mutation::Set>(&write)) count(set->key);
        else if (const auto* add = std::get_if<Mutation::Add>(&write)) count(add->key);
        else count(std::get<Mutation::Operate>(write).target);
    }
    if (op)
        for (std::size_t j = 0; j < writes.sources; ++j)
            count(std::get<Mutation::Operate>(group[j].write).source);
    std::ranges::sort(missing);
    return std::cmp_less_equal(std::ranges::unique(missing).begin() - missing.begin(), room);
}

ScoreResult score_query_result(const Scoreboard& board, const ScoreQuery& query) {
    switch (query.kind) {
    case ScoreQuery::get:
        return board.get({query.holder, query.objective});
    case ScoreQuery::objectives:
        return static_cast<std::int32_t>(board.objectives().size());
    case ScoreQuery::holders:
        return static_cast<std::int32_t>(board.holder_count());
    case ScoreQuery::holder_scores:
        return static_cast<std::int32_t>(std::ranges::count_if(board.objectives(), [&](const auto& entry) {
            return entry.second.scores.contains(query.holder);
        }));
    }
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
