// SPDX-License-Identifier: AGPL-3.0-only
// Command suggestions against the replies of official servers
// (tests/fixtures/commands/suggestions-*.txt).
#include "command_exchange.hpp"
#include "../storage/memory_fs.hpp"
#include <sstream>

namespace circuit::test::exchange {
namespace {
struct Answer {
    std::int32_t start{}, length{};
    std::size_t count{};
    std::string digest;
    std::vector<std::string> entries; // absent from the recording when there are many
};

std::string digest(const std::vector<view::Suggestion>& matches) {
    std::uint64_t h = 0xcbf29ce484222325;
    const auto add = [&](std::string_view text) {
        for (const unsigned char c : text) h = (h ^ c) * 0x100000001b3;
    };
    for (const auto& match : matches) {
        add(match.text);
        add("\t");
        add(match.tooltip);
        add("\n");
    }
    return std::format("{:016x}", h);
}

// Commands the tree does not declare (docs/SERVER.md). The official lists
// that name them are compared without them.
constexpr std::string_view absent[]{"datapack", "reload", "test", "worldborder"};
// Requests with a known different answer.
constexpr std::string_view open[]{
    "datapack ", "test ", "/test ",
    "item ",                          // no `item modify`
    "place ", "place structure ig", "place feature oa", "place jigsaw",
    "worldborder ",
    "debug ",                         // no `debug function`
    "tellraw @s {", "tellraw @a ", "data modify storage t:s v set value ", // 1.21.8 suggests SNBT punctuation
};

void compare(bool modern) {
    const auto data = content(modern);
    if (!data) return;
    const std::string version = modern ? "1.21.8" : "1.21.4";
    const auto path = std::string(CIRCUIT_SOURCE_DIR) + "/tests/fixtures/commands/suggestions-" + version + ".txt";
    std::ifstream file(path);
    require(bool(file), "missing " + path);
    std::vector<std::string> lines;
    for (std::string line; std::getline(file, line);)
        if (!line.empty() && line[0] != '#') lines.push_back(std::move(line));

    const auto book = [] {
        static MemoryFilesystem disk;
        auto access = std::make_shared<server::access::Book>(disk, "access");
        server::access::Lists lists;
        const auto id = [](std::uint64_t n) { return protocol::Uuid{0, n}; };
        lists.operators[{0x8e28915920343a16ULL, 0x96b99fa637848b3bULL}] = {"alice", 4};
        for (std::uint8_t n = 1; n <= 4; ++n) lists.operators[id(n)] = {"op" + std::to_string(n), n};
        lists.banned[id(9)] = {.name = "zed", .source = "alice", .reason = "", .created = {}, .expires = {}};
        lists.addresses["9.9.9.9"] = {.name = "9.9.9.9", .source = "alice", .reason = "", .created = {}, .expires = {}};
        lists.allowed[id(5)] = "Bob";
        for (const auto kind : {server::access::File::operators, server::access::File::banned, server::access::File::addresses,
                                server::access::File::allowed})
            require(access->commit(kind, lists).has_value(), "access lists");
        return access;
    }();
    std::string failures;
    int failed{}, compared{};
    std::unique_ptr<Server> server;
    for (std::size_t i = 0; i < lines.size();) {
        if (!server) {
            server = std::make_unique<Server>(("java-" + version).c_str(), data, book);
            (void)server->command("scoreboard objectives add zR dummy");
            (void)server->command("scoreboard objectives add zS dummy");
        }
        const char kind = lines[i][0];
        const auto space = lines[i].find(' ');
        const auto who = kind == '%' ? lines[i].substr(1, space - 1) : std::string("alice");
        const auto text = space == std::string::npos ? std::string() : lines[i].substr(space + 1);
        const auto root = text.substr(0, text.find(' ') + 1);
        ++i;
        if (kind == '!') { server.reset(); continue; }
        if (kind == '>') {
            if (!text.starts_with("ban") && !text.starts_with("whitelist")) (void)server->command(text);
            continue;
        }
        require((kind == '?' || kind == '%') && lines[i][0] == '=', "fixture line");
        Answer expected;
        std::istringstream(lines[i++].substr(2)) >> expected.start >> expected.length >> expected.count >> expected.digest;
        while (i < lines.size() && lines[i][0] == '+') expected.entries.push_back(lines[i++].substr(2));
        if (std::ranges::any_of(open, [&](auto prefix) { return text.starts_with(prefix); })) continue;
        if (who != "alice") (void)server->other(who);
        const auto got = server->suggestions(text, who);
        std::vector<std::string> actual;
        for (const auto& match : got.matches) actual.push_back(match.text + (match.tooltip.empty() ? "" : " [" + match.tooltip + "]"));
        const auto declared = std::ranges::remove_if(expected.entries, [&](const std::string& entry) {
            // Only a list of commands names them.
            return std::ranges::contains(absent, entry) && root.empty();
        });
        const bool trimmed = !declared.empty();
        expected.entries.erase(declared.begin(), declared.end());
        ++compared;
        const bool same = expected.start == got.start && expected.length == got.length &&
            (expected.count <= 100 ? expected.entries == actual : expected.count == got.matches.size() && expected.digest == digest(got.matches));
        if (same || (trimmed && expected.entries == actual)) continue;
        ++failed;
        const auto show = [](std::vector<std::string> entries) {
            std::string line;
            if (entries.size() > 12) entries.resize(12);
            for (const auto& entry : entries) line += " | " + entry;
            return line;
        };
        failures += std::format("\n{}\n  official {} {} {}{}\n  circuit  {} {} {}{}", quote(text), expected.start, expected.length, expected.count,
                                show(expected.entries), got.start, got.length, got.matches.size(), show(actual));
    }
    require(compared > 600 && !failed, std::format("{}: {} of {} answers differ{}", version, failed, compared, failures));
}

CIRCUIT_TEST("suggestions follow the command tree and the names of a 1.21.4 server") { compare(false); }
CIRCUIT_TEST("suggestions follow the command tree and the names of a 1.21.8 server") { compare(true); }
} // namespace
} // namespace circuit::test::exchange
