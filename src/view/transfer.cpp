// SPDX-License-Identifier: AGPL-3.0-only
#include "transfer.hpp"
#include "command_feedback.hpp"
#include "../server/command_target.hpp"
#include <circuit/protocol/codec.hpp>
#include <charconv>

namespace circuit::view::transfer {
using namespace command_feedback;

std::expected<Destination, CommandError> parse(std::string_view text, bool modern) {
    const auto error = [&](std::string key, std::size_t pos) {
        return std::unexpected(CommandError{translated(std::move(key)), pos});
    };
    if (!text.starts_with("transfer ") || text.size() == 9)
        return error("command.unknown.command", text.size());
    Destination result;
    std::size_t cursor = 9;
    if (text[cursor] == '"' || text[cursor] == '\'') {
        const auto quote = text[cursor++];
        while (cursor < text.size() && text[cursor] != quote) {
            if (text[cursor] == '\\') {
                if (++cursor == text.size()) break;
                if (text[cursor] != quote && text[cursor] != '\\')
                    return std::unexpected(CommandError{translated("parsing.quote.escape",
                        strings({text.substr(cursor, 1)})), cursor});
            }
            result.host += text[cursor++];
        }
        if (cursor == text.size()) return error("parsing.quote.expected.end", cursor);
        ++cursor;
    } else {
        const auto allowed = [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                   (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-' || c == '+';
        };
        while (cursor < text.size() && allowed(text[cursor])) result.host += text[cursor++];
        if (result.host.empty()) return error("command.unknown.argument", cursor);
    }
    // A client's command is text already, but a console may read any bytes.
    if (const auto units = protocol::utf16_units(result.host); !units || *units > 32767)
        return error("command.unknown.argument", 9);
    if (cursor == text.size()) return result;
    if (text[cursor] != ' ') return error("command.expected.separator", cursor);
    const auto start = ++cursor;
    while (cursor < text.size() && (text[cursor] == '-' || text[cursor] == '.' ||
           (text[cursor] >= '0' && text[cursor] <= '9'))) ++cursor;
    if (cursor == start) return error("parsing.int.expected", start);
    const auto token = text.substr(start, cursor - start);
    std::int32_t value{};
    const auto [end, ec] = std::from_chars(token.data(), token.data() + token.size(), value);
    if (ec != std::errc{} || end != token.data() + token.size())
        return std::unexpected(CommandError{translated("parsing.int.invalid", strings({token})), start});
    if (value < 1 || value > 65535)
        return std::unexpected(CommandError{numeric_arguments(value < 1 ? "argument.integer.low" : "argument.integer.big",
                                                          {value < 1 ? 1 : 65535, value}, modern), start});
    result.port = static_cast<std::uint16_t>(value);
    if (cursor == text.size()) return result;
    if (text[cursor] != ' ') return error("command.expected.separator", cursor);
    result.recipients = text.substr(++cursor);
    if (result.recipients.empty()) return error("command.unknown.argument", cursor);
    if (result.recipients.starts_with('@')) {
        if (!server::valid_player_selector(result.recipients, true)) {
            if (const auto why = server::player_selector_error(result.recipients))
                return error(std::string(why->reason), cursor + why->offset);
            return error("argument.player.entities", cursor);
        }
    } else if (const auto space = result.recipients.find(' '); space != text.npos)
        return error("command.unknown.argument", cursor + space + 1);
    return result;
}
} // namespace circuit::view::transfer
