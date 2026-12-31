// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// A script of a random play test: what players and the host do to a small
// world, one action per line (tests/soak/README.md lists them). A failure is
// reported as such a script, and one in tests/soak/cases is a test case.
namespace circuit::test::soak {

struct Script {
    std::string version{"java-1.21.8"};
    std::uint64_t seed{1};          // of the world
    std::uint32_t every{1};         // ticks between two full checks
    bool oracle{true};              // beside the runtime; it takes most of the time of a run
    std::string expect;             // part of the message of a defect that is known and not repaired yet
    std::vector<std::string> notes; // comment lines at the top
    std::vector<std::string> lines;

    [[nodiscard]] std::string text() const {
        std::ostringstream out;
        for (const auto& note : notes) out << "# " << note << '\n';
        out << "version " << version << "\nseed " << seed << "\nevery " << every << '\n';
        if (!oracle) out << "oracle no\n";
        if (!expect.empty()) out << "expect " << expect << '\n';
        for (const auto& line : lines) out << line << '\n';
        return out.str();
    }
    static Script parse(std::istream& in) {
        Script s;
        std::string line;
        while (std::getline(in, line)) {
            const auto rest = [&] { return line.substr(line.find(' ') + 1); };
            if (line.empty()) continue;
            if (line.starts_with("# ")) { if (s.lines.empty()) s.notes.push_back(line.substr(2)); }
            else if (line.starts_with("#")) continue;
            else if (line.starts_with("version ")) s.version = rest();
            else if (line.starts_with("seed ")) s.seed = std::stoull(rest());
            else if (line.starts_with("every ")) s.every = static_cast<std::uint32_t>(std::stoul(rest()));
            else if (line == "oracle no") s.oracle = false;
            else if (line.starts_with("expect ")) s.expect = rest();
            else s.lines.push_back(line);
        }
        if (!s.every) throw std::invalid_argument("every: at least one tick");
        return s;
    }
    static Script load(const std::filesystem::path& file) {
        std::ifstream in(file);
        if (!in) throw std::runtime_error("cannot read " + file.string());
        return parse(in);
    }
};

} // namespace circuit::test::soak
