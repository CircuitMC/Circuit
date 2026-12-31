// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "shrink.hpp"
#include "wander.hpp"
#include "roses.hpp"
#include "wounds.hpp"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <iostream>

// Random play against the checks of rig.hpp (README.md in this directory).
// Without arguments the program is a test program like the others.
namespace circuit::test::soak {
namespace {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

std::string story(const Failure& f, const Script& script) {
    auto out = std::format("{}\n  at turn {}, line {} of {}\n", f.signature(), f.tick, f.line, script.lines.size());
    out += std::format("  message: {}\n", f.what());
    if (!f.aside.empty()) out += "  " + f.aside + "\n";
    if (const auto place = f.place(); !place.empty()) out += "  thrown in:\n" + place;
    return out;
}

std::vector<std::pair<std::string, Script>> cases() {
    std::vector<std::pair<std::string, Script>> out;
    for (const auto& entry : fs::directory_iterator(fs::path(CIRCUIT_SOURCE_DIR) / "tests/soak/cases"))
        if (entry.path().extension() == ".soak") out.emplace_back(entry.path().stem().string(), Script::load(entry.path()));
    std::ranges::sort(out, {}, &std::pair<std::string, Script>::first);
    return out;
}
bool matches(const Failure& f, const std::string& expect) {
    return !expect.empty() && (f.kind + ": " + f.what()).find(expect) != std::string::npos;
}
// The case that already describes this failure.
std::string known(const Failure& f) {
    for (const auto& [name, script] : cases()) if (matches(f, script.expect)) return name;
    return {};
}

bool jars(const std::string& version) {
    return official_jar(version == "java-1.21.4" ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8") != nullptr;
}

void random_case(std::uint64_t seed, std::uint64_t ticks) {
    Tally tally;
    Wanderer wanderer(seed);
    if (!jars(wanderer.script.version)) return;
    const auto failure = wanderer.run(ticks, tally);
    if (!failure || !known(*failure).empty()) return;
    auto shown = wanderer.script;
    auto last = *failure;
    shown = shrink(std::move(shown), last, std::chrono::seconds(60));
    throw std::runtime_error(std::format("seed {}: {}\nthe script, for a file in tests/soak/cases:\n{}", seed, story(last, shown), shown.text()));
}

void script_case(const Script& script) {
    if (!jars(script.version)) return;
    Tally tally;
    const auto failure = play(script, tally);
    if (script.expect.empty()) require(!failure, failure ? story(*failure, script) : "");
    else {
        require(failure.has_value(), "the script no longer fails: remove its `expect` line, and it guards the repair from now on");
        // Naming the place takes seconds in a debug build, so only for a surprise.
        if (!matches(*failure, script.expect))
            throw std::runtime_error("expected \"" + script.expect + "\" but got " + story(*failure, script));
    }
}

struct Options {
    std::uint64_t first{1}, last{UINT64_MAX}, step{1}, ticks{600};
    std::chrono::seconds limit{3600}, shrinking{120};
    int samples{2};
    fs::path out{"."};
};

int hunt(const Options& o) {
    struct Found { std::vector<std::uint64_t> seeds; int shrunk{}; std::string known; };
    std::map<std::string, Found> found;
    Tally tally;
    const auto start = Clock::now();
    fs::create_directories(o.out);
    const auto report = [&] {
        std::ofstream file(o.out / "summary.txt");
        file << tally.text();
        for (const auto& [signature, f] : found) {
            file << std::format("{} times{}: {}\n    seeds", f.seeds.size(), f.known.empty() ? "" : " (known: " + f.known + ")", signature);
            for (const auto seed : f.seeds) file << ' ' << seed;
            file << '\n';
        }
    };
    for (auto seed = o.first; seed <= o.last && Clock::now() - start < o.limit; seed += o.step) {
        Wanderer wanderer(seed);
        auto failure = wanderer.run(o.ticks, tally);
        if (failure) {
            const auto signature = failure->signature();
            auto& f = found[signature];
            f.seeds.push_back(seed);
            if (f.seeds.size() == 1) f.known = known(*failure);
            std::cout << std::format("seed {} ({}): {}", seed, wanderer.script.version, story(*failure, wanderer.script)) << std::flush;
            if (f.shrunk < o.samples) {
                ++f.shrunk;
                auto small = shrink(wanderer.script, *failure, o.shrinking);
                small.notes = {std::format("seed {}", seed)};
                std::istringstream lines(story(*failure, small));
                for (std::string line; std::getline(lines, line);) small.notes.push_back(line);
                std::ofstream(o.out / std::format("seed-{}.soak", seed)) << small.text();
                std::cout << "shrunk:\n" << small.text() << std::endl;
            }
        }
        report();
    }
    std::cout << tally.text();
    for (const auto& [signature, f] : found) std::cout << f.seeds.size() << " times: " << signature << '\n';
    return found.empty() ? 0 : 1;
}

int usage() {
    std::cerr << "soak_tests                      run the cases, like every test program\n"
                 "soak_tests run [options]        random play until the time is over\n"
                 "    --seeds a..b  --step n  --ticks n  --seconds n  --shrink seconds  --samples n  --out directory\n"
                 "soak_tests play <file>...       run scripts and tell how they end\n"
                 "soak_tests shrink <file>        shorten a script that fails\n";
    return 2;
}

int command(const std::vector<std::string>& args) {
    // Without the data packs most of the rules have nothing to do.
    if (!jars("java-1.21.4") || !jars("java-1.21.8")) return std::cerr << "both jar variables must be set\n", 2;
    if (args[0] == "play" && args.size() > 1) {
        int failed = 0;
        for (std::size_t i = 1; i < args.size(); ++i) {
            const auto script = Script::load(args[i]);
            Tally tally;
            const auto failure = play(script, tally);
            std::cout << args[i] << ": " << (failure ? story(*failure, script) : "no failure\n") << (std::getenv("CIRCUIT_SOAK_TALLY") ? tally.text() : "");
            failed += failure.has_value();
        }
        return failed ? 1 : 0;
    }
    if (args[0] == "shrink" && args.size() == 2) {
        auto script = Script::load(args[1]);
        Tally tally;
        auto failure = play(script, tally);
        if (!failure) return std::cout << "no failure\n", 0;
        script = shrink(std::move(script), *failure, std::chrono::seconds(600));
        script.notes.clear();
        std::cout << story(*failure, script) << script.text();
        return 1;
    }
    if (args[0] != "run" || args.size() % 2 == 0) return usage();
    Options o;
    for (std::size_t i = 1; i < args.size(); i += 2) {
        const auto& value = args[i + 1];
        const auto seconds = [&] { return std::chrono::seconds(std::stoll(value)); };
        if (args[i] == "--seeds") {
            const auto dots = value.find("..");
            o.first = std::stoull(value);
            if (dots != value.npos) o.last = std::stoull(value.substr(dots + 2));
            else o.last = o.first;
        } else if (args[i] == "--step") o.step = std::max(1ull, std::stoull(value));
        else if (args[i] == "--ticks") o.ticks = std::stoull(value);
        else if (args[i] == "--seconds") o.limit = seconds();
        else if (args[i] == "--shrink") o.shrinking = seconds();
        else if (args[i] == "--samples") o.samples = std::stoi(value);
        else if (args[i] == "--out") o.out = value;
        else return usage();
    }
    return hunt(o);
}
} // namespace

CIRCUIT_TEST("every creature is shown to be hurt by every cause, with and without damage") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) if (jars(version)) every_wound(version);
}

CIRCUIT_TEST("every creature is hurt by the blocks that hurt it on the official server, and by no other") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) if (jars(version)) every_contact(version);
}

CIRCUIT_TEST("a player and items are hurt by the blocks that hurt them on the official server") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) if (jars(version)) player_contacts(version);
}

CIRCUIT_TEST("the blast of a creature spares the things that the official server spares") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) if (jars(version)) blasted_things(version);
}

CIRCUIT_TEST("a wither rose withers and grows as on the official server") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) if (jars(version)) wither_roses(version);
}

CIRCUIT_TEST("a script of random play does the same twice") {
    for (const std::uint64_t seed : {2, 3}) {
        Tally first, second;
        Wanderer wanderer(seed);
        if (!jars(wanderer.script.version)) return;
        const auto a = wanderer.run(80, first);
        const auto b = play(wanderer.script, second);
        require(a.has_value() == b.has_value() && (!a || a->signature() == b->signature()), "the same end");
        require(first.ticks == second.ticks && first.kinds == second.kinds && first.commands == second.commands, "the same course");
    }
}
} // namespace circuit::test::soak

int main(int argc, char** argv) {
    using namespace circuit::test;
    try {
        if (argc > 1) return soak::command({argv + 1, argv + argc});
        Suite suite("soak_tests");
        for (std::uint64_t seed = 1; seed <= 6; ++seed)
            suite.run(std::format("random play from seed {} agrees with the oracle and survives every save", seed),
                      [seed] { soak::random_case(seed, 120); });
        for (auto& [name, script] : soak::cases())
            suite.run("play script " + name, [script] { soak::script_case(script); });
        return suite.finish();
    } catch (const std::exception& e) {
        std::cerr << "soak_tests: " << e.what() << '\n';
        return 2;
    }
}
