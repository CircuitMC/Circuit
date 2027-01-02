// SPDX-License-Identifier: AGPL-3.0-only
// Every argument and every end of a command that the official servers refuse (tests/fixtures/commands/syntax.txt).
#include "command_exchange.hpp"
#include <set>

namespace circuit::test::exchange {
namespace {
std::vector<std::string> fields(std::string_view line) {
    std::vector<std::string> out;
    for (std::size_t at = 0; at <= line.size();) {
        const auto end = std::min(line.find('\t', at), line.size());
        out.emplace_back(line.substr(at, end - at));
        at = end + 1;
    }
    return out;
}

std::string unquoted(std::string_view json) {
    auto value = server::snbt::read(json, 0, true);
    require(value && value->tag.type() == TagType::string, "a command as JSON text");
    return value->tag.text();
}

// The reason, its arguments and the position, as tools/probe/syntax_fixture.py writes them.
std::string refusal(const std::string& command, const std::vector<std::string>& lines) {
    constexpr std::string_view head = "{color:\"red\",extra:[{translate:\"", tail = "}],text:\"\"}", with = "\",with:[", mark = ",underlined:1b}";
    if (lines.empty() || !lines[0].starts_with(head) || !lines[0].ends_with(tail)) return "?";
    auto reason = std::string_view(lines[0]).substr(head.size(), lines[0].size() - head.size() - tail.size());
    std::string out;
    if (const auto at = reason.find(with); at != reason.npos)
        out = std::string(reason.substr(0, at)) + '\t' + std::string(reason.substr(at + with.size(), reason.size() - at - with.size() - 1));
    else out = std::string(reason.substr(0, reason.size() - 1)) + '\t';
    if (lines.size() == 1) return out + "\t-";
    auto cursor = command.size();
    constexpr std::string_view red = "{color:\"red\",text:";
    if (const auto end = lines[1].rfind(mark); end != std::string::npos) {
        const auto start = lines[1].rfind(red, end) + red.size();
        cursor -= unquoted(std::string_view(lines[1]).substr(start, end - start)).size();
    }
    return out + '\t' + std::to_string(cursor);
}

CIRCUIT_TEST("a text that is no command is refused with the official reason and position") {
    const std::string root = CIRCUIT_SOURCE_DIR "/tests/fixtures/commands/";
    std::set<std::string> open;
    {
        std::ifstream file(root + "syntax_open.txt");
        for (std::string line; std::getline(file, line);)
            if (!line.empty() && line[0] != '#') open.insert(line);
    }
    std::string failures;
    for (const bool modern : {false, true}) {
        const auto data = content(modern, "syntax");
        if (!data) continue;
        const std::string version = modern ? "1.21.8" : "1.21.4";
        // The setup alone makes `datapack` and `reload` known.
        Server server(("java-" + version).c_str(), data, {}, false, [](view::Sessions::Config&) {});
        for (const auto* line : {"scoreboard objectives add o dummy", "team add red", "bossbar add t:a \"x\"", "data merge storage t:a {a:1}",
                                 "tp @s 0.5 -60 0.5", "setblock 1 -60 1 chest", "advancement grant @s everything"})
            (void)server.command(line);
        std::ifstream file(root + "syntax.txt");
        require(bool(file), "missing syntax.txt");
        std::size_t compared{}, wrong{};
        for (std::string line; std::getline(file, line);) {
            if (line.empty() || line[0] == '#') continue;
            const auto part = fields(line);
            // command, then "." or "?" or three fields, then "=" or the same again
            std::vector<std::string> answers;
            for (std::size_t i = 1; i < part.size();) {
                if (part[i] == "." || part[i] == "?" || part[i] == "=") answers.push_back(part[i++]);
                else answers.push_back(part.at(i) + '\t' + part.at(i + 1) + '\t' + part.at(i + 2)), i += 3;
            }
            require(answers.size() == 2, "two answers: " + line);
            const auto expected = modern && answers[1] != "=" ? answers[1] : answers[0];
            if (expected == "." || expected == "?") continue;
            const auto command = unquoted(part[0]);
            const auto found = refusal(command, server.command(command));
            require(server.sessions.find(server.id) != nullptr, "disconnected by " + command);
            ++compared;
            const auto known = open.contains(version + '\t' + part[0]);
            if ((found == expected) != known) continue;
            ++wrong;
            if (known) failures += std::format("\n{} {} no longer open", version, command);
            else failures += std::format("\n{}\t{}\n  official {}\n  circuit  {}", version, part[0], expected, found);
        }
        require(compared > 1000, "a whole recording");
        if (wrong) failures += std::format("\n{}: {} of {} differ", version, wrong, compared);
    }
    require(failures.empty(), failures);
}
} // namespace
} // namespace circuit::test::exchange
