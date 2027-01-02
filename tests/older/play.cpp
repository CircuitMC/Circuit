// SPDX-License-Identifier: AGPL-3.0-only
// Random worlds under the rule sets before v15, whose results never change.
// tools/older_rules.py builds this file in a copy of a released source and in
// this one, lets both programs play the same worlds and compares them. So it
// uses only what both sources declare. See README.md.
//
//   older_play play <folder> <first> <count> [options]
//     --ticks N      commands and ticks of each world (100)
//     --scene N      one scene (see world.hpp) in every world, by number
//     --engine NAME  strict or oracle
//     --jobs N       processes, one world each
//     --saves write|read   the states that worlds are opened from in the
//                          middle: kept in the folder, or taken from there
//     --state T FILE, --trace T    the state or trace after tick T
//   older_play differ <state> <state>    names the first difference
#include "world.hpp"
#include <circuit/server/data_report.hpp>
#include <iostream>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
using namespace circuit::test;
using namespace circuit::test::older;

std::shared_ptr<const GameData> data_of(const VersionBundle& bundle) {
    static std::map<std::string, std::shared_ptr<const GameData>> known;
    auto& data = known[std::string(bundle.id)];
    const char* jar = std::getenv(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
    if (!data && jar && *jar) data = circuit::server::load_game_data(bundle, {jar, {}}).value();
    return data;
}

int play(const Options& options, int first, int count, int jobs) {
    std::filesystem::create_directories(options.folder);
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) (void)data_of(**BundleRegistry::select_for_simulation(version));
    const auto name = [&](int world) { return options.folder / std::format("{}.log", world); };
    std::map<pid_t, int> running;
    const auto wait_one = [&] {
        int status{};
        const auto child = ::wait(&status);
        const auto it = running.find(child);
        if (it == running.end()) return;
        if (WIFSIGNALED(status)) std::ofstream(name(it->second), std::ios::app) << "\nsignal " << WTERMSIG(status) << "\n";
        running.erase(it);
    };
    for (int world = first; world < first + count; ++world) {
        while (running.size() >= static_cast<std::size_t>(jobs)) wait_one();
        const auto child = ::fork();
        if (child < 0) throw std::runtime_error("no process for a world");
        if (child) {
            running[child] = world;
            continue;
        }
        std::ofstream out(name(world));
        ::alarm(300);
        const rlimit most{rlim_t{6} << 30, rlim_t{6} << 30};
        ::setrlimit(RLIMIT_AS, &most);
        try {
            World(world, options, out).run();
        } catch (const std::exception& e) {
            out << "threw " << e.what() << '\n';
        }
        out.flush();
        ::_exit(0);
    }
    while (!running.empty()) wait_one();
    return 0;
}

WorldDump read_state(const char* file) {
    std::ifstream in(file, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(in), {}};
    const auto back = circuit::storage::decode_checkpoint(std::as_bytes(std::span(text)));
    if (!back) throw std::runtime_error(std::string(file) + ": " + back.error());
    return back->state;
}
int differ(const char* was, const char* is) {
    const auto a = read_state(was), b = read_state(is);
    std::cout << first_difference(a, b) << '\n';
    for (const auto& level : b.levels) {
        const auto& before = a.level(level.dimension);
        std::map<BlockPos, std::uint32_t> cells(before.blocks.begin(), before.blocks.end());
        const auto text = [](std::uint32_t raw) { return raw ? block_notation(*BlockState::decode(raw)) : "air"; };
        int shown{};
        for (const auto& [p, raw] : level.blocks) {
            const auto it = cells.find(p);
            const auto old = it == cells.end() ? 0 : it->second;
            if (old != raw && ++shown < 12) std::cout << std::format("  block {} {} {}: {} instead of {}\n", p.x, p.y, p.z, text(raw), text(old));
            if (it != cells.end()) cells.erase(it);
        }
        for (const auto& [p, raw] : cells) if (++shown < 12) std::cout << std::format("  block {} {} {}: air instead of {}\n", p.x, p.y, p.z, text(raw));
    }
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    const std::vector<std::string> words(argv + 1, argv + argc);
    try {
        if (words.size() == 3 && words[0] == "differ") return differ(argv[2], argv[3]);
        if (words.size() < 4 || words[0] != "play") throw std::invalid_argument("older_play play <folder> <first> <count> [options] | differ <state> <state>");
        Options options;
        options.data = data_of;
        options.folder = words[1];
        int jobs = 4;
        for (std::size_t i = 4; i < words.size(); ++i) {
            const auto& option = words[i];
            const auto next = [&] { return ++i < words.size() ? words[i] : throw std::invalid_argument(option + ": a value is missing"); };
            if (option == "--ticks") options.ticks = std::stoi(next());
            else if (option == "--scene") options.scene = std::stoi(next());
            else if (option == "--jobs") jobs = std::stoi(next());
            else if (option == "--engine") options.oracle = next() == "oracle";
            else if (option == "--saves") (next() == "write" ? options.write_saves : options.read_saves) = true;
            else if (option == "--trace") options.trace_at = std::stoi(next());
            else if (option == "--state") options.state_at = std::stoi(next()), options.state_file = next();
            else throw std::invalid_argument("unknown option " + option);
        }
        return play(options, std::stoi(words[2]), std::stoi(words[3]), jobs);
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 2;
    }
}
