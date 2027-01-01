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
