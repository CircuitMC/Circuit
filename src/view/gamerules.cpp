// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "../server/server_data.hpp"
#include "command_feedback.hpp"
#include <circuit/gameplay/work_limits.hpp>
#include <algorithm>
#include <charconv>
#include <expected>

namespace circuit::view {
namespace {
using namespace command_feedback;

// The two versions scan a numeric prefix before validating it. A bad
// integer points at the start, a missing separator at the first unread byte.
std::expected<std::int32_t, Tag> integer(std::string_view input, std::size_t& cursor, std::string_view name) {
    const auto rest = input.substr(cursor);
    const auto number = rest.substr(0, rest.find_first_not_of("0123456789.-"));
    if (number.empty()) return std::unexpected(translated("parsing.int.expected"));
    std::int32_t value{};
    const auto [end, ec] = std::from_chars(number.data(), number.data() + number.size(), value);
    if (ec != std::errc{} || end != number.data() + number.size())
        return std::unexpected(translated("parsing.int.invalid", strings({number})));
    const auto [low, maximum] = gameplay::game_rule_range(name);
    const auto high = std::min(maximum, gameplay::rule_work_limit(name));
    if (value < low || value > high) {
        auto args = Tag::list(TagType::int_);
        args.push(Tag::int_(value < low ? low : high));
        args.push(Tag::int_(value));
        return std::unexpected(translated(value < low ? "argument.integer.low" : "argument.integer.big", std::move(args)));
    }
    cursor += number.size();
    return value;
}

std::expected<std::int32_t, Tag> boolean(std::string_view input, std::size_t& cursor) {
    const auto start = cursor;
    std::string word;
    const auto first = input[cursor];
    if (first == '"' || first == '\'') {
        ++cursor;
        while (cursor < input.size() && input[cursor] != first) {
            if (input[cursor] == '\\') {
                if (++cursor == input.size()) break;
                if (input[cursor] != first && input[cursor] != '\\') {
                    auto end = cursor + 1;
                    while (end < input.size() && continuation(input[end])) ++end;
                    return std::unexpected(translated("parsing.quote.escape", strings({input.substr(cursor, end - cursor)})));
                }
            }
            word += input[cursor++];
        }
        if (cursor == input.size()) return std::unexpected(translated("parsing.quote.expected.end"));
        ++cursor;
    } else {
        const auto rest = input.substr(cursor);
        word = rest.substr(0, rest.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.+"));
        cursor += word.size();
    }
    if (word.empty()) return std::unexpected(translated("parsing.bool.expected"));
    if (word == "true") return 1;
    if (word == "false") return 0;
    cursor = start;
    return std::unexpected(translated("parsing.bool.invalid", strings({word})));
}
} // namespace

bool Sessions::rule_set(std::string_view name) const {
    return bundle_.schema.game_rule(name) && gameplay::game_rule_value(bundle_, game_rules_, name);
}

void Sessions::announce_rule(const contracts::SetGameRule& rule, net::Outbox& out) {
    if (config_.chunk_projection != ChunkProjection::current) return;
    if (rule.name == "doImmediateRespawn") broadcast(wire_.game_event(11, rule.value ? 1.f : 0.f), out);
    else if (rule.name == "doLimitedCrafting") broadcast(wire_.game_event(12, rule.value ? 1.f : 0.f), out);
    else if (rule.name == "reducedDebugInfo")
        for (const auto& [id, p] : players_) out.send(id, wire_.entity_event(p.number, rule.value ? 22 : 23));
}

void Sessions::gamerule_command(const Player& sender, std::string_view input, net::Outbox& out) {
    auto cursor = std::string_view("gamerule").size();
    const auto send = [&](const Tag& message) { out.send(sender.id, wire_.system_chat(message)); };
    const auto fail = [&](Tag error) {
        send(red_line(std::move(error)));
        send(context(input, cursor, bundle_.protocol >= 770));
    };
    // A lone trailing space is left at the cursor. A separator followed by
    // more input consumes exactly one space, including before an error.
    if (cursor == input.size()) return fail(translated("command.unknown.command"));
    if (cursor + 1 == input.size()) return fail(translated("command.unknown.argument"));
    const auto tail = input.substr(++cursor);
    const auto name = tail.substr(0, tail.find(' '));
    const auto* rule = bundle_.schema.game_rule(name);
    const bool minecarts = config_.data && data::selects_experiment(config_.data->experiment(), "minecart_improvements");
    if (!rule || !gameplay::game_rule_enabled(*rule, minecarts)) return fail(translated("command.unknown.argument"));
    cursor += name.size();
    const bool flag = rule->type == contracts::GameRuleType::boolean;
    const auto text = [flag](std::int32_t value) {
        return flag ? std::string(value ? "true" : "false") : std::to_string(value);
    };
    if (cursor == input.size()) {
        if (!rule_set("sendCommandFeedback")) return;
        const auto value = gameplay::game_rule_value(bundle_, game_rules_, name);
        return send(translated("commands.gamerule.query", strings({name, text(value)})));
    }
    if (cursor + 1 == input.size()) return fail(translated("command.unknown.argument"));
    ++cursor;
    auto value = flag ? boolean(input, cursor) : integer(input, cursor, name);
    if (!value) return fail(std::move(value.error()));
    if (cursor != input.size()) {
        if (input[cursor] != ' ') return fail(translated("command.expected.separator"));
        if (cursor + 1 < input.size()) ++cursor;
        return fail(translated("command.unknown.argument"));
    }
    const contracts::SetGameRule set{std::string(name), *value};
    if (!gameplay::check_game_rule(bundle_, set, minecarts)) return;
    constexpr auto level = contracts::DimensionId::overworld;
    if (name == "spawnChunkRadius" && *value > 0) {
        // Test the full footprint before admitting the rule. Zero removes
        // the start ticket and therefore needs no loadable columns.
        const auto center = spawn_column(sender.id);
        const auto ticket_level = static_cast<std::uint8_t>(32 - *value);
        if (!center || !gameplay::TicketSet{}.add({1, *center, 0, contracts::TicketType::start, ticket_level},
                                                  level, 0, bundle_.limits))
            return send(protocol::nbt::colored_text("Circuit cannot load spawn chunks beyond the world border.", "red"));
    }
    const auto admission = commands_.admit(set, level);
    if (!admission) return send(protocol::nbt::colored_text("Circuit could not queue the game rule change.", "red"));
    actions_.emplace(*admission, Action{sender.id});
    // Queries in the same input batch see earlier admitted changes. The
    // engine applies the persistent writes in that order on the next tick.
    gameplay::set_game_rule(bundle_, game_rules_, set);
    if (name == "doDaylightCycle") daylight_ = *value != 0;
    if (config_.use_spawn_radius && name == "spawnRadius") spawn_radius_ = *value;
    announce_rule(set, out);
    // Even without an operator menu, the new value controls its own reply.
    if (rule_set("sendCommandFeedback")) send(translated("commands.gamerule.set", strings({name, text(*value)})));
}
} // namespace circuit::view
