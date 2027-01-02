// SPDX-License-Identifier: AGPL-3.0-only
#include "score_command.hpp"
#include "entity_selector.hpp"
#include "anvil_scores.hpp"
#include "../view/title.hpp"
#include "score_criterion.hpp"
#include <circuit/protocol/content.hpp>
#include <algorithm>
#include <charconv>
#include <set>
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

using Control = contracts::ScoreControl;
using Action = Control::Action;
using Format = contracts::ScoreFormat;
using Label = contracts::BossTitle;

std::optional<Label> component(Text text, bool modern) {
    const auto parsed = view::written_component(text, 0, modern);
    if (!parsed) return {};
    return anvil::score_data::title(*parsed, true);
}

std::optional<Format> number_format(Words fields, bool modern) {
    if (fields.rest.empty()) return Format{};
    const auto kind = fields.take();
    if (kind == "blank" && fields.rest.empty()) return Format{Format::Kind::blank};
    if (kind == "fixed") {
        if (auto label = component(fields.rest, modern)) return Format{Format::Kind::fixed, std::move(*label)};
    } else if (kind == "styled") {
        const auto style = fields.rest;
        if (!style.starts_with('{') || !style.ends_with('}')) return {};
        const auto contents = style.substr(1, style.size() - 2);
        // Parse style fields with the version's component grammar.
        std::string wrapped = R"({"text":"")";
        if (!contents.empty()) wrapped.append(",").append(contents);
        auto value = component(wrapped.append("}"), modern);
        if (value && value->text.empty()) return Format{Format::Kind::styled, std::move(*value)};
    }
    return {};
}

using Parsed = std::expected<ScoreRequest, ScoreError>;
using Mutation = contracts::ScoreMutation;

Parsed objectives(Words fields, int protocol_id) {
    const bool modern = protocol_id == 772;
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
    if (verb == "add") {
        const auto criterion = full_criterion(fields.take());
        if (!valid_criterion(criterion, protocol_id)) return std::unexpected(syntax);
        Mutation::Create def{id, id, std::string(criterion)};
        if (!fields.rest.empty()) {
            auto title = component(fields.rest, modern);
            if (!title) return std::unexpected(invalid_text);
            def.display = std::exchange(title->text, {});
            def.style = std::move(*title);
        }
        return Mutation{std::move(def)};
    }
    if (verb == "modify") {
        const auto kind = fields.take();
        if (kind == "displayname") {
            auto label = component(fields.rest, modern);
            if (!label) return std::unexpected(invalid_text);
            if (!label->present && label->color.empty()) return Mutation{Mutation::Rename{id, std::move(label->text)}};
            return Mutation{Control{Action::title, id, {}, 0, {}, std::move(label)}};
        }
        if (kind == "displayautoupdate" && (fields.rest == "true" || fields.rest == "false"))
            return Mutation{Control{Action::automatic, id, {}, fields.rest == "true"}};
        if (kind == "numberformat") {
            auto format = number_format(fields, modern);
            if (!format) return std::unexpected(invalid_text);
            return Mutation{Control{Action::format, id, {}, 0, std::move(*format)}};
        }
        if (kind == "rendertype" && (fields.rest == "integer" || fields.rest == "hearts"))
            return Mutation{Mutation::Render{id, fields.rest == "hearts"}};
    }
    return std::unexpected(syntax);
}

struct Binding {
    bool syntax_only{};
    std::vector<Text> targets{}, sources{};
    const protocol::ContentTables* tables{};
    std::vector<std::string> wildcard{};
    bool selector(Text token, bool multiple) const {
        return valid_player_selector(token, multiple) ||
               (tables && !selector::check(token, *tables, multiple));
    }
};

Parsed players(Words fields, ScoreSource source, Binding* batch) {
    const auto verb = fields.take();
    if (verb == "list" && fields.rest.empty()) return ScoreQuery{ScoreQuery::holders};
    const auto resolve = [&](Text token, bool multiple, bool operand = false) -> Text {
        if (token == "*" && batch && multiple) {
            if (batch->syntax_only) return "_";
            if (!source.scores || !source.scores->holder_count() || source.scores->holder_count() > max_score_targets)
                return {};
            if (batch->wildcard.empty()) batch->wildcard = source.scores->holders();
            auto& selected = operand ? batch->sources : batch->targets;
            for (const auto& key : batch->wildcard) selected.push_back(key);
            return selected.front();
        }
        if (!token.starts_with('@') || token == "@s") return resolve_score_holder(token, source);
        if (!batch) return {};
        if (batch->syntax_only) return batch->selector(token, multiple) ? Text{"_"} : Text{};
        if (!multiple) return resolve_score_holder(token, source);
        auto& selected = operand ? batch->sources : batch->targets;
        if (source.entities) {
            if (auto names = (*source.entities)(token, true)) {
                selected = std::move(*names);
                return selected.empty() ? Text{} : selected.front();
            }
        }
        selected = select_player_names(token, source.player, source.online, true, source.allow_position,
                                             source.origin, source.scores, source.dimension);
        return selected.empty() ? Text{} : selected.front();
    };
    const auto display = verb == "display" ? fields.take() : Text{};
    const auto token = fields.take();
    const auto holder = resolve(token, verb != "list" && verb != "get");
    if (!Scoreboard::valid_holder(holder)) return std::unexpected(invalid_name);
    if (verb == "list" && fields.rest.empty()) return ScoreQuery{ScoreQuery::holder_scores, std::string(holder)};
    const auto objective = fields.take();
    if (verb == "reset" && objective.empty()) return Mutation{Mutation::Reset{std::string(holder), {}}};
    if (!Scoreboard::valid_objective(objective)) return std::unexpected(invalid_name);
    if (verb == "reset" && fields.rest.empty())
        return Mutation{Mutation::Reset{std::string(holder), std::string(objective)}};
    if (verb == "enable" && fields.rest.empty())
        return Mutation{Control{Action::enable, std::string(objective), std::string(holder)}};
    if (verb == "display") {
        Control control{Action::name, std::string(objective), std::string(holder)};
        if (display == "numberformat") {
            auto format = number_format(fields, source.protocol == 772);
            if (!format) return std::unexpected(invalid_text);
            control.action = Action::row_format;
            control.format = std::move(*format);
        } else if (display == "name") {
            if (!fields.rest.empty()) {
                control.display = component(fields.rest, source.protocol == 772);
                if (!control.display) return std::unexpected(invalid_text);
            }
        } else return std::unexpected(syntax);
        return Mutation{std::move(control)};
    }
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
            for (const auto name : {token, source_token}) {
                if (name == "*") return std::unexpected(syntax);
                if (!name.starts_with('@') || valid_player_selector(name, false)) continue;
                if (batch && batch->syntax_only && batch->selector(name, false)) continue;
                const auto single = source.entities ? (*source.entities)(name, false) : std::nullopt;
                if (!single || single->size() != 1) return std::unexpected(syntax);
            }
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
    const auto root = fields.take();
    if (root == "trigger") {
        if (source.player.empty()) return std::unexpected(denied);
        Control use{Action::trigger, std::string(fields.take()), std::string(source.player)};
        if (!fields.rest.empty()) {
            const auto kind = fields.take();
            if (kind != "add" && kind != "set") return std::unexpected(syntax);
            use.action = kind == "add" ? Action::add : Action::set;
            const auto* end = fields.rest.data() + fields.rest.size();
            const auto [ptr, ec] = std::from_chars(fields.rest.data(), end, use.number);
            if (ec != std::errc{} || ptr != end) return std::unexpected(syntax);
        }
        if (!use.valid()) return std::unexpected(invalid_name);
        return Mutation{std::move(use)};
    }
    if (root != "scoreboard") return std::unexpected(syntax);
    const auto branch = fields.take();
    if (branch == "objectives") return objectives(fields, source.protocol);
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
    if (const auto* control = std::get_if<Control>(&mutation.write)) {
        auto copy = *control;
        copy.holder = name;
        return {std::move(copy)};
    }
    const auto& op = std::get<M::Operate>(mutation.write);
    return {M::Operate{{name, op.target.objective()}, op.op, op.source}};
}
} // namespace

std::string_view resolve_score_holder(Text token, ScoreSource source) {
    if (!source.allowed) return {};
    if (source.entities && token.starts_with('@')) {
        if (auto names = (*source.entities)(token, false)) return names->size() == 1 ? names->front() : Text{};
    }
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
Parsed check_score_statement(Text command, const protocol::ContentTables* tables = nullptr) {
    // Only the grammar matters while reading a pack. Never persist the
    // placeholder used for syntax validation in a function or replay.
    Binding syntax{true, {}, {}, tables};
    ScoreSource source{true, "_"};
    if (tables) source.protocol = tables->protocol();
    return parse(command, source, &syntax);
}
} // namespace

bool valid_score_write(Text command) {
    const auto request = check_score_statement(command);
    return request && std::holds_alternative<Mutation>(*request);
}

bool valid_score_statement(Text command, const protocol::ContentTables* tables) {
    return check_score_statement(command, tables).has_value();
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
    if (const auto* team = std::get_if<contracts::TeamWrite>(&group.front().write)) {
        if (writes.sources != 1 || !std::ranges::all_of(group, [&](const auto& entry) {
            const auto* op = std::get_if<contracts::TeamWrite>(&entry.write);
            return op && op->action == team->action && op->team == team->team;
        })) return false;
        if (group.size() == 1 || team->action != contracts::TeamWrite::Action::join) return true;
        // Membership has its own budget. A move reuses the old slot.
        const auto room = Scoreboard::max_scores - board.member_count();
        if (room >= group.size() && pending <= room - group.size()) return true;
        if (pending) return false;
        std::set<Text> missing;
        for (const auto& entry : group) {
            const auto& member = std::get<contracts::TeamWrite>(entry.write).member;
            if (board.membership(member).empty()) missing.insert(member);
        }
        return missing.size() <= room;
    }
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
        else if (const auto* control = std::get_if<Control>(&write)) {
            if (board.get({control->holder, control->objective}) == std::unexpected(ScoreError::missing_score))
                missing.emplace_back(control->holder, control->objective);
        } else count(std::get<Mutation::Operate>(write).target);
    }
    if (op)
        for (std::size_t j = 0; j < writes.sources; ++j)
            count(std::get<Mutation::Operate>(group[j].write).source);
    std::ranges::sort(missing);
    return std::cmp_less_equal(std::ranges::unique(missing).begin() - missing.begin(), room);
}

ScoreResult score_query_result(const Scoreboard& board, const ScoreQuery& query) {
    switch (query.kind) {
    case ScoreQuery::team_list:
        return static_cast<std::int32_t>(board.teams().size());
    case ScoreQuery::team_roster: {
        const auto team = board.teams().find(query.objective);
        if (team == board.teams().end()) return std::unexpected(ScoreError::unknown_objective);
        return static_cast<std::int32_t>(team->second.members.size());
    }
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
    case ScoreQuery::team_list:
        for (const auto& [name, _] : board.teams()) out.names.push_back(name);
        break;
    case ScoreQuery::team_roster: {
        const auto team = board.teams().find(query.objective);
        if (team == board.teams().end()) return std::unexpected(ScoreError::unknown_objective);
        const auto& members = team->second.members;
        out.names.assign(members.begin(), members.end());
        break;
    }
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
