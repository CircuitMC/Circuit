// SPDX-License-Identifier: AGPL-3.0-only
#include "score_feedback.hpp"
#include "title.hpp"
#include "command_feedback.hpp"
#include "operation_feedback.hpp"
#include "team_text.hpp"
#include "../server/entity_selector.hpp"
#include "../server/functions.hpp"
#include "../server/score_criterion.hpp"
#include "../server/styled_literal.hpp"
#include <algorithm>
#include <charconv>

namespace circuit::view::score_feedback {
using namespace contracts;
using command_feedback::translated;
using gameplay::ScoreError;
using protocol::nbt::TagType;
using Args = std::vector<Tag>;

namespace {
Tag say(std::string key, Args args, const Names& names) {
    return command_feedback::typed_arguments(std::move(key), std::move(args), names.modern);
}

Tag red(Tag message) {
    auto extra = Tag::list(TagType::compound);
    extra.push(std::move(message));
    auto line = Tag::compound();
    line.set("extra", std::move(extra));
    line.set("text", Tag::string(""));
    line.set("color", Tag::string("red"));
    return line;
}

Tag plain(std::string_view text) { return Tag::string(std::string(text)); }
Tag number(std::int64_t value) { return Tag::int_(static_cast<std::int32_t>(value)); }

Tag hover(std::string_view text, bool modern) {
    auto event = Tag::compound();
    event.set("action", Tag::string("show_text"));
    event.set(modern ? "value" : "contents", plain(text));
    return event;
}

Tag display_text(const gameplay::Scoreboard::Objective& objective) {
    auto title = objective.settings.style;
    title.text = objective.display;
    return server::styled_literal(title);
}

// "[Kills]", with the objective's name on hover.
Tag objective(std::string_view name, const Names& names) {
    const auto& all = names.board.objectives();
    const auto found = all.find(name);
    auto text = found == all.end() ? plain(name) : display_text(found->second);
    auto inner = Tag::compound();
    inner.set(names.modern ? "hover_event" : "hoverEvent", hover(name, names.modern));
    if (text.type() == TagType::string) inner.set("text", std::move(text));
    else for (std::size_t i = 0; i < text.keys().size(); ++i) inner.set(text.keys()[i], text.items()[i]);
    auto with = Tag::list(TagType::compound);
    with.push(std::move(inner));
    return translated("chat.square_brackets", std::move(with));
}

Tag team(std::string_view name, const Names& names) {
    const auto found = names.board.teams().find(name);
    return found == names.board.teams().end() ? plain(name) : team_text::label(name, found->second, names.modern, false);
}

// "a, b, c" with gray commas. One entry stands alone.
Tag joined(std::vector<Tag> parts) {
    if (parts.size() == 1) return std::move(parts.front());
    auto extra = Tag::list(TagType::compound);
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i) extra.push(protocol::nbt::colored_text(", ", "gray"));
        extra.push(message_text::part(std::move(parts[i])));
    }
    auto line = Tag::compound();
    line.set("extra", std::move(extra));
    line.set("text", Tag::string(""));
    return line;
}

constexpr std::string_view slots[]{"list", "sidebar", "below_name", "sidebar.team.black", "sidebar.team.dark_blue",
    "sidebar.team.dark_green", "sidebar.team.dark_aqua", "sidebar.team.dark_red", "sidebar.team.dark_purple",
    "sidebar.team.gold", "sidebar.team.gray", "sidebar.team.dark_gray", "sidebar.team.blue", "sidebar.team.green",
    "sidebar.team.aqua", "sidebar.team.red", "sidebar.team.light_purple", "sidebar.team.yellow", "sidebar.team.white"};

std::string option_key(TeamWrite::Action action) {
    using enum TeamWrite::Action;
    switch (action) {
    case display: return "name";
    case color: return "color";
    case friendly_fire: return "friendlyfire";
    case see_invisible: return "seeFriendlyInvisibles";
    case name_visibility: return "nametagVisibility";
    case death_visibility: return "deathMessageVisibility";
    case collision: return "collisionRule";
    case prefix: return "prefix";
    default: return "suffix";
    }
}

std::string_view objective_of(const ScoreMutation& command, const gameplay::Scoreboard& board) {
    using M = ScoreMutation;
    return std::visit([&]<class T>(const T& data) -> std::string_view {
        if constexpr (std::is_same_v<T, M::Set> || std::is_same_v<T, M::Add>) return data.key.objective();
        else if constexpr (std::is_same_v<T, M::Operate>)
            return board.objectives().contains(data.target.objective()) &&
                   !(readonly_score(board.objectives().find(data.target.objective())->second.settings.criterion)) &&
                   (!board.objectives().contains(data.source.objective()) || data.op == ScoreOperation::swap)
                ? data.source.objective() : data.target.objective();
        else if constexpr (std::is_same_v<T, M::Display> || std::is_same_v<T, M::Reset>)
            return data.objective ? std::string_view(*data.objective) : std::string_view{};
        else if constexpr (std::is_same_v<T, TeamWrite>) return data.team;
        else return data.objective;
    }, command.write);
}
} // namespace

Tag holder_label(std::string_view holder, Tag name, bool modern) {
    if (name.type() == TagType::string && name.text() == holder) return name;
    auto label = Tag::compound();
    if (name.type() == TagType::string) label.set("text", std::move(name));
    else for (std::size_t i = 0; i < name.keys().size(); ++i) label.set(name.keys()[i], name.items()[i]);
    label.set("insertion", plain(holder));
    label.set(modern ? "hover_event" : "hoverEvent", hover(holder, modern));
    return label;
}

Prior prior(const ScoreMutation& command, const Names& names) {
    using M = ScoreMutation;
    const auto& board = names.board;
    const auto known = [&](std::string_view name) {
        const auto found = board.objectives().find(name);
        return found == board.objectives().end() ? nullptr : &found->second;
    };
    if (const auto* gone = std::get_if<M::Remove>(&command.write)) return {objective(gone->objective, names)};
    if (const auto* gone = std::get_if<TeamWrite>(&command.write); gone && gone->action == TeamWrite::Action::remove)
        return {team(gone->team, names)};
    if (const auto* rename = std::get_if<M::Rename>(&command.write)) {
        const auto* old = known(rename->objective);
        return {{}, old && old->display == rename->display && old->settings.style == BossTitle{}};
    }
    if (const auto* render = std::get_if<M::Render>(&command.write)) {
        const auto* old = known(render->objective);
        return {{}, old && old->hearts == render->hearts};
    }
    if (const auto* control = std::get_if<ScoreControl>(&command.write)) {
        const auto* old = known(control->objective);
        if (!old) return {};
        if (control->action == ScoreControl::Action::automatic) return {{}, old->settings.automatic == (control->number != 0)};
        if (control->action == ScoreControl::Action::title && control->display) {
            auto style = *control->display;
            const auto same = style.text == old->display;
            style.text.clear();
            return {{}, same && style == old->settings.style};
        }
    }
    return {};
}

std::optional<Tag> success(const ScoreMutation& command, std::size_t targets, std::int32_t total, bool removing,
                           const Prior& before, const Names& names) {
    using M = ScoreMutation;
    if (before.quiet) return {};
    const std::string objectives = "commands.scoreboard.objectives.", players = "commands.scoreboard.players.";
    const bool one = targets == 1;
    const auto count = number(static_cast<std::int64_t>(targets));
    const std::string amount = one ? "single" : "multiple";
    return std::visit([&]<class T>(const T& data) -> std::optional<Tag> {
        if constexpr (std::is_same_v<T, M::Create>)
            return say(objectives + "add.success", {objective(data.objective, names)}, names);
        else if constexpr (std::is_same_v<T, M::Remove>)
            return say(objectives + "remove.success", {before.label.value_or(plain(data.objective))}, names);
        else if constexpr (std::is_same_v<T, M::Rename>)
            return say(objectives + "modify.displayname", {plain(data.objective), objective(data.objective, names)}, names);
        else if constexpr (std::is_same_v<T, M::Render>)
            return say(objectives + "modify.rendertype", {objective(data.objective, names)}, names);
        else if constexpr (std::is_same_v<T, M::Display>) {
            if (!data.objective) return say(objectives + "display.cleared", {plain(slots[data.slot])}, names);
            return say(objectives + "display.set",
                       {plain(slots[data.slot]), display_text(names.board.objectives().find(*data.objective)->second)}, names);
        } else if constexpr (std::is_same_v<T, M::Set>) {
            const auto name = objective(data.key.objective(), names);
            return say(players + "set.success." + amount,
                       {name, one ? names.holder(data.key.holder()) : count, number(data.value)}, names);
        } else if constexpr (std::is_same_v<T, M::Add>) {
            const auto name = objective(data.key.objective(), names);
            const auto delta = number(removing ? -static_cast<std::int64_t>(data.delta) : data.delta);
            const auto key = players + (removing ? "remove" : "add") + ".success." + amount;
            if (one) return say(key, {delta, name, names.holder(data.key.holder()), number(total)}, names);
            return say(key, {delta, name, count}, names);
        } else if constexpr (std::is_same_v<T, M::Reset>) {
            auto who = one ? names.holder(data.holder) : count;
            if (!data.objective) return say(players + "reset.all." + amount, {std::move(who)}, names);
            return say(players + "reset.specific." + amount, {objective(*data.objective, names), std::move(who)}, names);
        } else if constexpr (std::is_same_v<T, M::Operate>) {
            const auto name = objective(data.target.objective(), names);
            if (one) return say(players + "operation.success.single", {name, names.holder(data.target.holder()), number(total)}, names);
            return say(players + "operation.success.multiple", {name, count}, names);
        } else if constexpr (std::is_same_v<T, TeamWrite>) {
            using enum TeamWrite::Action;
            const std::string root = "commands.team.";
            const auto label = [&] { return team(data.team, names); };
            const auto option = root + "option." + option_key(data.action);
            switch (data.action) {
            case create: return say(root + "add.success", {label()}, names);
            case remove: return say(root + "remove.success", {before.label.value_or(plain(data.team))}, names);
            case empty: return say(root + "empty.success", {number(total), label()}, names);
            case join: return say(root + "join.success." + amount, {one ? names.holder(data.member) : count, label()}, names);
            case leave: return say(root + "leave.success." + amount, {one ? names.holder(data.member) : count}, names);
            case color: return say(option + ".success", {label(), plain(team_colors[data.option])}, names);
            case friendly_fire:
            case see_invisible: return say(option + (data.option ? ".enabled" : ".disabled"), {label()}, names);
            case name_visibility:
            case death_visibility:
                return say(option + ".success", {label(), translated("team.visibility." + std::string(team_visibility[data.option]))}, names);
            case collision:
                return say(option + ".success", {label(), translated("team.collision." + std::string(team_collision[data.option]))}, names);
            case display: return say(option + ".success", {label()}, names);
            case prefix:
            case TeamWrite::Action::suffix: return say(option + ".success", {server::styled_literal(data.text)}, names);
            }
            return {};
        } else {
            using enum ScoreControl::Action;
            const auto label = objective(data.objective, names);
            const auto formatted = data.format.kind != ScoreFormat::Kind::inherited;
            const auto who = [&] { return one ? names.holder(data.holder) : count; };
            switch (data.action) {
            case enable:
                if (one) return say(players + "enable.success.single", {label, names.holder(data.holder)}, names);
                return say(players + "enable.success.multiple", {label, number(total)}, names);
            case trigger: return say("commands.trigger.simple.success", {label}, names);
            case add: return say("commands.trigger.add.success", {label, number(data.number)}, names);
            case set: return say("commands.trigger.set.success", {label, number(data.number)}, names);
            case automatic:
                return say(objectives + (data.number ? "modify.displayAutoUpdate.enable" : "modify.displayAutoUpdate.disable"),
                           {plain(data.objective), label}, names);
            case format:
                return say(objectives + (formatted ? "modify.objectiveFormat.set" : "modify.objectiveFormat.clear"),
                           {plain(data.objective)}, names);
            case title: return say(objectives + "modify.displayname", {plain(data.objective), label}, names);
            case ScoreControl::Action::name:
                if (data.display)
                    return say(players + "display.name.set.success." + amount, {server::styled_literal(*data.display), who(), label}, names);
                return say(players + "display.name.clear.success." + amount, {who(), label}, names);
            case row_format:
                return say(players + (formatted ? "display.numberFormat.set.success." : "display.numberFormat.clear.success.") + amount,
                           {who(), label}, names);
            }
            return {};
        }
    }, command.write);
}

std::optional<Tag> failure(ScoreError error, const ScoreMutation& command, const Names& names) {
    using enum ScoreError;
    const auto fail = [&](std::string key, Args args = {}) { return red(say(std::move(key), std::move(args), names)); };
    const auto* write = std::get_if<TeamWrite>(&command.write);
    const auto* control = std::get_if<ScoreControl>(&command.write);
    const auto name = objective_of(command, names.board);
    switch (error) {
    case unknown_objective: return fail(write ? "team.notFound" : "arguments.objective.notFound", {plain(name)});
    case duplicate_objective: return fail(write ? "commands.team.add.duplicate" : "commands.scoreboard.objectives.add.duplicate");
    case division_by_zero: return fail("arguments.operation.div0");
    case denied: {
        if (!control) return fail("arguments.objective.readonly", {plain(name)});
        if (control->action == ScoreControl::Action::enable) return fail("commands.scoreboard.players.enable.invalid");
        const auto found = names.board.objectives().find(name);
        const bool trigger = found != names.board.objectives().end() && found->second.settings.criterion == "trigger";
        return fail(trigger ? "commands.trigger.failed.unprimed" : "commands.trigger.failed.invalid");
    }
    case unchanged_slot:
        if (control) return fail("commands.scoreboard.players.enable.failed");
        if (const auto* shown = std::get_if<ScoreMutation::Display>(&command.write))
            return fail(shown->objective ? "commands.scoreboard.objectives.display.alreadySet"
                                         : "commands.scoreboard.objectives.display.alreadyEmpty");
        if (write) {
            using enum TeamWrite::Action;
            if (write->action == empty) return fail("commands.team.empty.unchanged");
            const auto option = "commands.team.option." + option_key(write->action);
            if (write->action == friendly_fire || write->action == see_invisible)
                return fail(option + (write->option ? ".alreadyEnabled" : ".alreadyDisabled"));
            return fail(option + ".unchanged");
        }
        return {};
    default: return {};
    }
}

std::vector<Tag> answer(const server::ScoreQuery& query, const std::expected<server::ScoreReply, ScoreError>& reply,
                        const Names& names) {
    using Kind = server::ScoreQuery::Kind;
    const std::string players = "commands.scoreboard.players.";
    const auto fail = [&](std::string key, Args args) { return std::vector{red(say(std::move(key), std::move(args), names))}; };
    if (!reply) {
        if (query.kind == Kind::team_roster) return fail("team.notFound", {plain(query.objective)});
        if (reply.error() == ScoreError::missing_score)
            return fail(players + "get.null", {plain(query.objective), names.holder(query.holder)});
        if (reply.error() == ScoreError::unknown_objective) return fail("arguments.objective.notFound", {plain(query.objective)});
        return {};
    }
    std::vector<Tag> parts;
    const auto count = number(reply->result);
    switch (query.kind) {
    case Kind::get:
        return {say(players + "get.success", {names.holder(query.holder), count, objective(query.objective, names)}, names)};
    case Kind::objectives:
        for (const auto& name : reply->names) parts.push_back(objective(name, names));
        if (parts.empty()) return {translated("commands.scoreboard.objectives.list.empty")};
        return {say("commands.scoreboard.objectives.list.success", {count, joined(std::move(parts))}, names)};
    case Kind::holders:
        for (const auto& name : reply->names) parts.push_back(plain(name));
        if (parts.empty()) return {translated(players + "list.empty")};
        return {say(players + "list.success", {count, joined(std::move(parts))}, names)};
    case Kind::holder_scores: {
        if (reply->scores.empty()) return {say(players + "list.entity.empty", {names.holder(query.holder)}, names)};
        parts.push_back(say(players + "list.entity.success", {names.holder(query.holder), count}, names));
        for (const auto& [id, value] : reply->scores)
            parts.push_back(say(players + "list.entity.entry", {objective(id, names), number(value)}, names));
        return parts;
    }
    case Kind::team_list:
        for (const auto& name : reply->names) parts.push_back(team(name, names));
        if (parts.empty()) return {translated("commands.team.list.teams.empty")};
        return {say("commands.team.list.teams.success", {count, joined(std::move(parts))}, names)};
    case Kind::team_roster:
        for (const auto& name : reply->names) parts.push_back(protocol::nbt::colored_text(name, "green"));
        if (parts.empty()) return {say("commands.team.list.members.empty", {team(query.objective, names)}, names)};
        return {say("commands.team.list.members.success", {team(query.objective, names), count, joined(std::move(parts))}, names)};
    }
    return {};
}

std::optional<command_feedback::CommandError> misread(std::string_view text, const Names& names) {
    const auto words = server::command_words(text);
    using Fault = command_feedback::CommandError;
    const auto at = [&](std::size_t i, std::string key, Args args = {}) {
        return Fault{say(std::move(key), std::move(args), names), static_cast<std::size_t>(words[i].data() - text.data())};
    };
    // Some arguments are read whole before they are judged.
    const auto behind = [&](std::size_t i, std::string key, Args args = {}) {
        auto fault = at(i, std::move(key), std::move(args));
        *fault.cursor += words[i].size();
        return fault;
    };
    // The command ends before a required argument.
    const auto incomplete = [&] { return Fault{translated("command.unknown.command"), text.size()}; };
    const auto integer = [&](std::size_t i, std::int64_t low) -> std::optional<Fault> {
        std::int64_t value{};
        const auto word = words[i];
        const auto digits = word.find_first_not_of("-.0123456789");
        const auto used = word.substr(0, digits);
        if (used.empty()) return at(i, "parsing.int.expected");
        const auto [end, code] = std::from_chars(used.data(), used.data() + used.size(), value);
        if (code != std::errc{} || end != used.data() + used.size() || value > INT32_MAX || value < INT32_MIN)
            return at(i, "parsing.int.invalid", {plain(used)});
        if (value < low) return at(i, "argument.integer.low", {number(low), number(value)});
        return {};
    };
    const auto nobody = [&](std::size_t i) -> std::optional<Fault> {
        if (words[i] == "*" && !names.board.holder_count()) return Fault{translated("argument.scoreHolder.empty")};
        return {};
    };
    // One holder is wanted, but the selector could find more. Both versions
    // point behind it.
    const auto several = [&](std::size_t i) -> std::optional<Fault> {
        if (!words[i].starts_with('@') || !names.tables) return {};
        std::size_t end{};
        const auto from = static_cast<std::size_t>(words[i].data() - text.data());
        const auto selector = server::selector::read(text.substr(from), *names.tables, end);
        if (!selector || selector->single()) return {};
        return Fault{translated("argument.entity.toomany"), from + end};
    };
    // What the reader of text components has to say about the rest.
    const auto component = [&](std::size_t i) -> std::optional<Fault> {
        const auto from = static_cast<std::size_t>(words[i].data() - text.data());
        const ResolveText any = [](const auto&) { return Tag::string(""); };
        auto read = command_component(text.substr(from), from, names.modern, &any);
        if (read) return {};
        return std::move(read.error());
    };
    const auto n = words.size();
    if (!n) return {};
    if (words[0] == "scoreboard") {
        if (n < 3) return incomplete();
        const auto verb = words[2];
        if (words[1] == "objectives") {
            if (verb == "add") {
                if (n < 5) return incomplete();
                if (!server::valid_criterion(server::full_criterion(words[4]), names.modern ? 772 : 769)) return at(4, "argument.criteria.invalid", {plain(words[4])});
                if (n > 5) return component(5);
            } else if (verb == "setdisplay") {
                if (n < 4) return incomplete();
                if (!std::ranges::contains(slots, words[3])) return behind(3, "argument.scoreboardDisplaySlot.invalid", {plain(words[3])});
            } else if (verb == "modify") {
                if (n < 5 || (n < 6 && words[4] != "numberformat")) return incomplete();
                if (words[4] == "displayname") return component(5);
                if (words[4] == "rendertype" && words[5] != "hearts" && words[5] != "integer") return at(5, "command.unknown.argument");
            } else if (verb == "remove" && n < 4) return incomplete();
        } else if (words[1] == "players") {
            if (verb == "set" || verb == "add" || verb == "remove") {
                if (n < 6) return incomplete();
                if (auto bad = integer(5, verb == "set" ? INT32_MIN : 0)) return bad;
                return nobody(3);
            }
            if (verb == "operation") {
                if (n < 8) return incomplete();
                constexpr std::string_view known[]{"=", "+=", "-=", "*=", "/=", "%=", "<", ">", "><"};
                if (!std::ranges::contains(known, words[5])) return Fault{translated("arguments.operation.invalid")};
                if (auto bad = nobody(3)) return bad;
                return nobody(6);
            }
            if (verb == "get" || (verb == "list" && n > 3)) {
                if (auto bad = several(3)) return bad;
                if (verb == "list") return {};
                if (n < 5) return incomplete();
                if (words[3] == "*") return Fault{translated("argument.scoreHolder.empty")};
            }
            if ((verb == "enable" && n < 5) || (verb == "reset" && n < 4)) return incomplete();
            if ((verb == "enable" || verb == "reset")) return nobody(3);
        }
    } else if (words[0] == "team") {
        if (n < 2) return incomplete();
        const auto verb = words[1];
        if ((verb == "add" || verb == "remove" || verb == "empty" || verb == "join" || verb == "leave") && n < 3) return incomplete();
        if (verb == "join" && n > 4) return at(4, "command.unknown.argument");
        if (verb == "join" && n == 4 && text.ends_with(' ')) return behind(3, "command.unknown.argument");
        if (verb == "add" && n > 3) return component(3);
        if (verb == "modify") {
            if (n < 5) return incomplete();
            if (words[3] == "displayName" || words[3] == "prefix" || words[3] == "suffix") return component(4);
            if (words[3] == "color" && !std::ranges::contains(team_colors, words[4]))
                return behind(4, "argument.color.invalid", {plain(words[4])});
            const auto listed = [&](const auto& values) { return std::ranges::contains(values, words[4]); };
            if ((words[3] == "nametagVisibility" || words[3] == "deathMessageVisibility") && !listed(team_visibility))
                return at(4, "command.unknown.argument");
            if (words[3] == "collisionRule" && !listed(team_collision)) return at(4, "command.unknown.argument");
        }
    } else if (words[0] == "trigger") {
        if (n < 2 || n == 3) return incomplete();
        if (n == 4 && (words[2] == "add" || words[2] == "set")) return integer(3, INT32_MIN);
    }
    return {};
}
} // namespace circuit::view::score_feedback
