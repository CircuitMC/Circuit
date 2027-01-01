// SPDX-License-Identifier: AGPL-3.0-only
// Command suggestions against the replies of official servers
// (tests/fixtures/commands/suggestions-*.txt).
#include "command_exchange.hpp"
#include "../storage/memory_fs.hpp"
#include <filesystem>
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

// The recorder loaded the fixture directory under the name "tpack".
std::shared_ptr<const server::ServerData> recorded_packs(bool modern) {
    namespace fs = std::filesystem;
    const auto* jar = official_jar(modern ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
    if (!jar) return {};
    auto path = (fs::temp_directory_path() / "circuit-suggestions-XXXXXX").string();
    require(::mkdtemp(path.data()) != nullptr, "temporary pack directory");
    const auto pack = fs::path(path) / "tpack";
    fs::copy(fs::path(CIRCUIT_SOURCE_DIR) / "tests/fixtures/commands/pack", pack, fs::copy_options::recursive);
    const auto& bundle = **BundleRegistry::select_for_replay(modern ? "java-1.21.8" : "java-1.21.4", portal_rules);
    auto loaded = server::load_server_data(bundle, {jar, {pack}});
    fs::remove_all(path);
    require(loaded.has_value(), loaded ? "" : loaded.error());
    return std::make_shared<server::ServerData>(std::move(*loaded));
}

void compare(bool modern) {
    const auto data = recorded_packs(modern);
    if (!data) return;
    const std::string version = modern ? "1.21.8" : "1.21.4";
    const auto path = std::string(CIRCUIT_SOURCE_DIR) + "/tests/fixtures/commands/suggestions-" + version + ".txt";
    std::ifstream file(path);
    require(bool(file), "missing " + path);
    std::vector<std::string> lines;
    for (std::string line; std::getline(file, line);)
        if (!line.empty() && line[0] != '#') lines.push_back(std::move(line));

    const auto book = exchange::ranks();
    std::string failures;
    int failed{}, compared{};
    std::unique_ptr<Server> server;
    for (std::size_t i = 0; i < lines.size();) {
        if (!server) {
            server = std::make_unique<Server>(("java-" + version).c_str(), data, book, false, [](view::Sessions::Config& config) {
                config.reload = [](const auto&) { return std::future<view::Sessions::ApplyPacks>{}; };
            });
            (void)server->command("scoreboard objectives add zR dummy");
            (void)server->command("scoreboard objectives add zS dummy");
        }
        const char kind = lines[i][0];
        const auto space = lines[i].find(' ');
        const auto who = kind == '%' ? lines[i].substr(1, space - 1) : std::string("alice");
        const auto text = space == std::string::npos ? std::string() : lines[i].substr(space + 1);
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
        if (who != "alice") (void)server->other(who);
        const auto got = server->suggestions(text, who);
        std::vector<std::string> actual;
        for (const auto& match : got.matches) actual.push_back(match.text + (match.tooltip.empty() ? "" : " [" + match.tooltip + "]"));
        ++compared;
        const bool same = expected.start == got.start && expected.length == got.length && expected.count == got.matches.size() &&
            (expected.count <= 100 ? expected.entries == actual : expected.digest == digest(got.matches));
        if (same) continue;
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
    const auto requests = std::ranges::count_if(lines, [](const auto& line) { return line[0] == '?' || line[0] == '%'; });
    require(compared == requests && compared > 600 && !failed, std::format("{}: {} of {} answers differ{}", version, failed, compared, failures));
}

CIRCUIT_TEST("suggestions follow the command tree and the names of a 1.21.4 server") { compare(false); }
CIRCUIT_TEST("suggestions follow the command tree and the names of a 1.21.8 server") { compare(true); }

CIRCUIT_TEST("game test suggestions distinguish root names from permission to follow the branch") {
    for (const bool modern : {false, true}) {
        Server server(modern ? "java-1.21.8" : "java-1.21.4", {}, ranks());
        for (const std::string who : {"bob", "op1", "op2"}) {
            (void)server.other(who);
            // The recorded 't' replies include restricted command names even for bob.
            const auto roots = server.suggestions("t", who);
            require(roots.start == 0 && roots.length == 1 &&
                    digest(roots.matches) == (modern ? "9d180dd8768d5853" : "7c83dfc3f461af28"), who);
            const auto verbs = server.suggestions("test ", who);
            if (modern && who == "op2")
                require(verbs.start == 5 && verbs.length == 0 && verbs.matches.size() == 17 &&
                        digest(verbs.matches) == "a9100f84b648b297", "recorded game test literals");
            else require(verbs.start == 0 && verbs.length == 0 && verbs.matches.empty(), "no visible branch");
        }
        if (modern) {
            (void)server.command(R"(bossbar add t:b "x")");
            require(std::ranges::contains(server.suggestions("bossbar get ").matches, "t:b", &view::Suggestion::text) &&
                    !std::ranges::contains(server.suggestions("test create ").matches, "t:b", &view::Suggestion::text),
                    "the id of a game test does not draw from the boss bars");
        }

        // Circuit has no runner. Publishing the tree must not swallow the
        // existing private rejection or admit a command to the simulation.
        auto& observer = server.clients.at("op2");
        observer.chats.clear();
        const auto before = server.queue.next_admission();
        server.network.receive(server.id, server.play("chat_command").string("test run minecraft:always_pass").take());
        server.sessions.process(server.network, server.out, *server.engine);
        server.out.flush();
        server.receive(server.clients.at("alice"));
        server.receive(observer);
        const auto reply = server.messages();
        require(reply.size() == 2 && reply[0].contains(modern ? "argument.resource_selector.not_found" : "command.unknown.command") &&
                reply[1].contains(modern ? "click_event" : "clickEvent") && observer.chats.empty() &&
                server.queue.next_admission() == before, "declaration only");
    }
}

CIRCUIT_TEST("a command behind any number of bare execute parts is that command") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Server server(version);
        const auto plain = server.command("time query daytime");
        require(plain.size() == 1, "one answer");
        for (const int parts : {1, 2, 2700}) {
            std::string text;
            for (int i = 0; i < parts; ++i) text += "execute run ";
            require(server.command(text + "time query daytime") == plain, std::format("{} parts", parts));
        }
    }
}
} // namespace
} // namespace circuit::test::exchange
